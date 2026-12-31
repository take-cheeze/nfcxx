/*
edg_tidy_bridge.cc -- Unified two-tier EDG bridge for edg-tidy.

Compiled into libedgtidy-fe.a with EDG_MAIN=edg_tidy_edg_main, with:
  - preproc.c's cpp_driver() renamed -> we provide edg::cpp_driver() for Tier 1
    (fast raw-lexer checks with zero headers via `-E`).
  - cp_gen_be.c's back_end() renamed -> we provide edg::back_end() for Tier 2
    (single-pass semantic IL checks over the primary source file only).
*/

#include "basic_hdrs.h"
#include "fe_common.h"
#include "lexical.h"
#include "preproc.h"
#include "src_seq.h"
#include "il.h"
#include "types.h"
#include "const_ints.h"

#include "edg_tidy_bridge.h"

bool edg_tidy_threadsafe_statics = true;
#include "edg_utf8_column.h"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

BEGIN_EDG_NAMESPACE
int EDG_MAIN(int argc, char *argv[]);
END_EDG_NAMESPACE
USING_NAMESPACE_EDG

/* ========================================================================= */
/* Tier 1: Raw EDG Lexer                                                     */
/* ========================================================================= */

static EdgRawToken *g_tokens = NULL;
static size_t g_token_count = 0;
static size_t g_token_cap = 0;

static EdgByteColumns g_columns;
/* The text g_columns was loaded from, and where its lines start. */
static std::string g_text;
static std::vector<size_t> g_line_starts;

static void load_source(const char *path) {
  g_columns.load(path);
  g_text.clear();
  g_line_starts.assign(1, 0);
  if (FILE *f = fopen(path, "rb")) {
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) g_text.append(buf, n);
    fclose(f);
  }
  for (size_t i = 0; i < g_text.size(); ++i) {
    if (g_text[i] == '\n') g_line_starts.push_back(i + 1);
  }
}

/* Whether (to_line, to_col) lies in the arguments of a macro invoked at
   (line, col).  EDG's original position differs from the position for more
   than macro text, so the source has to show the invocation. */
static bool in_macro_arguments(uint32_t line, uint32_t col, uint32_t to_line, uint32_t to_col) {
  if (line == 0 || to_line < line || to_line > g_line_starts.size() || col == 0) return false;
  size_t i = g_line_starts[line - 1] + g_columns.byte_col(line, col) - 1;
  const size_t to = g_line_starts[to_line - 1] + g_columns.byte_col(to_line, to_col) - 1;
  const size_t name = i;
  while (i < g_text.size() && (isalnum((unsigned char)g_text[i]) || g_text[i] == '_')) ++i;
  if (i == name) return false;
  while (i < g_text.size() && (g_text[i] == ' ' || g_text[i] == '\t')) ++i;
  if (i >= g_text.size() || g_text[i] != '(' || to <= i || to >= g_text.size()) return false;
  for (int depth = 0; i <= to; ++i) {
    const char c = g_text[i];
    if (c == '(') ++depth;
    else if (c == ')' && --depth == 0) return false;
    else if (c == '"' || c == '\'') {
      for (++i; i < to && g_text[i] != c; ++i) {
        if (g_text[i] == '\\') ++i;
      }
    }
  }
  return true;
}

static void push_token(int kind, uint32_t line, uint32_t col,
                       const char *text, size_t len) {
  if (g_token_count == g_token_cap) {
    size_t new_cap = g_token_cap ? g_token_cap * 2 : 1024;
    EdgRawToken *nb = (EdgRawToken *)realloc(g_tokens, new_cap * sizeof(EdgRawToken));
    if (!nb) return;
    g_tokens = nb;
    g_token_cap = new_cap;
  }
  char *copy = (char *)malloc(len + 1);
  if (!copy) return;
  if (len > 0 && text != NULL) {
    memcpy(copy, text, len);
  }
  copy[len] = '\0';
  EdgRawToken *t = &g_tokens[g_token_count++];
  t->kind = kind;
  t->line = line;
  t->col = g_columns.byte_col(line, col);
  t->text = copy;
  t->len = (uint32_t)len;
}

static int map_edg_token(a_token_kind k) {
  switch (k) {
    case tok_end_of_source: return EDG_TOK_EOF;
    case tok_newline: return EDG_TOK_NEWLINE;
    case tok_identifier: return EDG_TOK_IDENTIFIER;
    case tok_pp_number:
    case tok_int_constant:
    case tok_float_constant:
    case tok_fixed_point_constant:
    case tok_digit_sequence:
      return EDG_TOK_NUMBER;
    case tok_string_literal:
      return EDG_TOK_STRING;
    case tok_char_constant:
      return EDG_TOK_CHAR;
    case tok_header_name:
      return EDG_TOK_HEADER_NAME;
    case tok_sharp: return EDG_TOK_SHARP;
    case tok_paste: return EDG_TOK_PASTE;
    case tok_lparen: return EDG_TOK_LPAREN;
    case tok_rparen: return EDG_TOK_RPAREN;
    case tok_lbracket: return EDG_TOK_LBRACKET;
    case tok_rbracket: return EDG_TOK_RBRACKET;
    case tok_lbrace: return EDG_TOK_LBRACE;
    case tok_rbrace: return EDG_TOK_RBRACE;
    case tok_semicolon: return EDG_TOK_SEMI;
    case tok_comma: return EDG_TOK_COMMA;
    case tok_colon: return EDG_TOK_COLON;
    case tok_colon_colon: return EDG_TOK_COLON_COLON;
    case tok_quest_mark: return EDG_TOK_QUESTION;
    case tok_period: return EDG_TOK_DOT;
    case tok_period_star: return EDG_TOK_DOT_STAR;
    case tok_arrow: return EDG_TOK_ARROW;
    case tok_arrow_star: return EDG_TOK_ARROW_STAR;
    case tok_ellipsis: return EDG_TOK_ELLIPSIS;
    case tok_compl: return EDG_TOK_TILDE;
    case tok_not: return EDG_TOK_EXCLAIM;
    case tok_plus: return EDG_TOK_PLUS;
    case tok_minus: return EDG_TOK_MINUS;
    case tok_plus_plus: return EDG_TOK_PLUS_PLUS;
    case tok_minus_minus: return EDG_TOK_MINUS_MINUS;
    case tok_star: return EDG_TOK_STAR;
    case tok_divide: return EDG_TOK_SLASH;
    case tok_remainder: return EDG_TOK_PERCENT;
    case tok_ampersand: return EDG_TOK_AMP;
    case tok_and_and: return EDG_TOK_AMP_AMP;
    case tok_or: return EDG_TOK_PIPE;
    case tok_or_or: return EDG_TOK_PIPE_PIPE;
    case tok_excl_or: return EDG_TOK_CARET;
    case tok_caret_caret: return EDG_TOK_CARET_CARET;
    case tok_lsplice: return EDG_TOK_LSPLICE;
    case tok_rsplice: return EDG_TOK_RSPLICE;
    case tok_lt: return EDG_TOK_LT;
    case tok_gt: return EDG_TOK_GT;
    case tok_le: return EDG_TOK_LE;
    case tok_ge: return EDG_TOK_GE;
    case tok_shift_left: return EDG_TOK_LT_LT;
    case tok_shift_right: return EDG_TOK_GT_GT;
    case tok_spaceship: return EDG_TOK_SPACESHIP;
    case tok_eq: return EDG_TOK_EQ_EQ;
    case tok_ne: return EDG_TOK_EXCLAIM_EQ;
    case tok_assign: return EDG_TOK_ASSIGN;
    case tok_times_assign:
    case tok_divide_assign:
    case tok_remainder_assign:
    case tok_plus_assign:
    case tok_minus_assign:
    case tok_shift_left_assign:
    case tok_shift_right_assign:
    case tok_and_assign:
    case tok_excl_or_assign:
    case tok_or_assign:
      return EDG_TOK_ASSIGN_OP;
    case tok_cuda_launch_open: return EDG_TOK_CUDA_OPEN;
    case tok_cuda_launch_close: return EDG_TOK_CUDA_CLOSE;
    case tok_backslash: return EDG_TOK_BACKSLASH;
    case tok_error: return EDG_TOK_ERROR;
    default: return EDG_TOK_UNKNOWN;
  }
}

/* ========================================================================= */
/* Tier 2: Semantic EDG IL Single-Pass Analyzer (primary file only)          */
/* ========================================================================= */

static int g_semantic_active = 0;
static EdgSemanticDiag *g_diags = NULL;
static size_t g_diag_count = 0;
static std::unordered_map<uint32_t, std::vector<size_t>> g_diags_by_line;
static size_t g_indexed_diags = 0;
static void tidy_forget_diag_index(void) {
  g_diags_by_line.clear();
  g_indexed_diags = 0;
}
static size_t g_diag_cap = 0;
static std::unordered_set<const void *> *g_visited = NULL;

static void push_sem_diag(int check_kind, const char *check_name,
                          uint32_t line, uint32_t col,
                          const char *msg, const char *entity_name) {
  if (g_diag_count == g_diag_cap) {
    size_t new_cap = g_diag_cap ? g_diag_cap * 2 : 64;
    EdgSemanticDiag *nb = (EdgSemanticDiag *)realloc(g_diags, new_cap * sizeof(EdgSemanticDiag));
    if (!nb) return;
    g_diags = nb;
    g_diag_cap = new_cap;
  }
  EdgSemanticDiag *d = &g_diags[g_diag_count++];
  d->check_kind = check_kind;
  d->check = check_name;
  d->header = -1;
  d->line = line;
  d->col = g_columns.byte_col(line, col);
  d->message = msg ? strdup(msg) : strdup("");
  d->entity_name = entity_name ? strdup(entity_name) : NULL;
}

/* The `;`-separated items of an option, or of `def` when it is not set. */
static std::vector<std::string> tidy_option_items(const char *check, const char *name, const char *def) {
  const char *set = edg_tidy_option(check, name);
  const std::string list = set != NULL ? set : def;
  std::vector<std::string> out;
  for (size_t at = 0; at <= list.size();) {
    size_t end = list.find(';', at);
    if (end == std::string::npos) end = list.size();
    size_t a = at, b = end;
    while (a < b && isspace((unsigned char)list[a])) ++a;
    while (b > a && isspace((unsigned char)list[b - 1])) --b;
    if (b > a) out.push_back(list.substr(a, b - a));
    at = end + 1;
  }
  return out;
}

static a_boolean tidy_matches_any(const std::vector<std::string> &patterns, const std::string &text) {
  for (const std::string &p : patterns) {
    if (edg_tidy_regex_found(p.c_str(), text.c_str())) return TRUE;
  }
  return FALSE;
}

static a_boolean tidy_type_allowed(const char *check, a_type_ptr t, const char *option = "AllowedTypes");

/* The name to push a finding of `check` under, when its alias has options of its
   own: tier2_checks.cc reads the mark. */
static const char *tidy_split_name(const char *check, a_boolean mine, const char *alias, a_boolean theirs) {
  if (mine && theirs) return check;
  return strdup((std::string(check) + (mine ? "!" : "=") + alias).c_str());
}

/* The headers to report, and the one the current pass over the IL is for
   (NULL: the primary file).  A pass sees its file as "the primary file". */
static const char *const *g_headers = NULL;
static size_t g_header_count = 0;
static const char *g_target = NULL;
static std::unordered_map<const void *, bool> g_target_files;

/* The file the current pass reports, for the checks that read its text. */
static const char *tidy_target_path(void) {
  if (g_target != NULL) return g_target;
  return il_header.primary_source_file != NULL ? il_header.primary_source_file->full_name : NULL;
}

static a_boolean tidy_in_primary(a_source_position *pos, a_line_number *line_out) {
  a_const_char *file_name = NULL, *full_name = NULL;
  a_boolean at_end = FALSE;
  if (pos == NULL || pos->seq == 0) return FALSE;
  a_source_file_ptr sfp = conv_seq_to_file_and_line(pos->seq, &file_name, &full_name,
                                                    line_out, &at_end);
  if (g_target == NULL) return sfp == il_header.primary_source_file;
  if (sfp == NULL || sfp == il_header.primary_source_file) return FALSE;
  auto found = g_target_files.find(sfp);
  if (found == g_target_files.end()) {
    char *real = sfp->full_name != NULL ? realpath(sfp->full_name, NULL) : NULL;
    found = g_target_files.emplace(sfp, real != NULL && strcmp(real, g_target) == 0).first;
    free(real);
  }
  return found->second;
}

/* Trivial copyability from the IL.  The front end's own
   is_trivially_copyable_type reads symbol data that is not there by the time
   the back end runs, and crashes; the macro sends every use here. */
static a_boolean tidy_trivially_copyable(a_type_ptr t) {
  if (t == NULL) return TRUE;
  t = skip_typerefs(t);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union) return TRUE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL) return FALSE;
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL) continue;
    if (r->is_virtual) return FALSE;
    if (r->compiler_generated || r->is_defaulted || r->is_deleted) continue;
    if (r->special_kind == sfk_destructor) return FALSE;
    const a_boolean assign = r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign;
    if (r->special_kind != sfk_constructor && !assign) continue;
    a_param_type_ptr p = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    if (p == NULL || (p->next != NULL && !p->next->has_default_arg)) continue;
    a_type_ptr pt = skip_typerefs(p->type);
    if (pt->kind == tk_pointer && (pt->variant.pointer.is_reference || pt->variant.pointer.is_rvalue_reference)) {
      pt = skip_typerefs(pt->variant.pointer.type);
    }
    if (pt == t) return FALSE;
  }
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    if (bc->is_virtual || !tidy_trivially_copyable(bc->type)) return FALSE;
  }
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    if (ft->kind != tk_pointer && !tidy_trivially_copyable(ft)) return FALSE;
  }
  return TRUE;
}

static const char *tidy_name(a_source_correspondence *corr) {
  if (corr == NULL) return NULL;
  if (corr->name_has_been_mangled && corr->unmangled_name_or_mangled_encoding != NULL) {
    return corr->unmangled_name_or_mangled_encoding;
  }
  return corr->name;
}

static a_boolean tidy_base_has_virtual_dtor(a_type_ptr cls) {
  a_class_type_supplement_ptr supp = class_type_supp(cls);
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    a_type_ptr base = skip_typerefs(bc->type);
    if (base->kind != tk_class && base->kind != tk_struct) continue;
    a_class_type_supplement_ptr bs = class_type_supp(base);
    for (an_il_entity_list_entry_ptr e = bs ? bs->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      if (r->special_kind == sfk_destructor && r->is_virtual) return TRUE;
    }
    if (tidy_base_has_virtual_dtor(base)) return TRUE;
  }
  return FALSE;
}

static a_boolean is_derived_from(a_type_ptr derived, a_type_ptr base) {
  if (!derived || !base) return FALSE;
  derived = skip_typerefs(derived);
  base = skip_typerefs(base);
  if (derived == base) return FALSE;
  if (derived->kind != tk_class && derived->kind != tk_struct) return FALSE;
  if (base->kind != tk_class && base->kind != tk_struct) return FALSE;
  a_class_type_supplement_ptr supp = class_type_supp(derived);
  if (!supp) return FALSE;
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    a_type_ptr bt = skip_typerefs(bc->type);
    if (bt == base || is_derived_from(bt, base)) return TRUE;
  }
  return FALSE;
}

static a_boolean g_body_uses_this = FALSE;
static a_boolean g_body_mutates_this = FALSE;
static a_type_ptr g_curr_owner_class = NULL;
static a_routine_ptr g_curr_routine = NULL;
static std::vector<a_variable_ptr> *g_local_vars = NULL;
static an_expr_node_ptr tidy_as_written(an_expr_node_ptr e);

/* An integer quotient that flows into `e` through parentheses and arithmetic. */
static an_expr_node_ptr tidy_int_division(an_expr_node_ptr e, int depth) {
  e = tidy_as_written(e);
  if (e == NULL || e->kind != enk_operation || depth > 8) return NULL;
  const an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (k == eok_divide) return e;
  if (k != eok_parens && k != eok_multiply && k != eok_add && k != eok_subtract && k != eok_negate) return NULL;
  for (; o != NULL; o = o->next) {
    if (an_expr_node_ptr d = tidy_int_division(o, depth + 1)) return d;
  }
  return NULL;
}

/* At the start of the quotient, or where its conversion was when that is in
   another file. */
static void tidy_report_int_division(an_expr_node_ptr d, a_line_number line, uint32_t col) {
  a_line_number dline = 0;
  if (d->expr_range.start.seq != 0 && tidy_in_primary(&d->expr_range.start, &dline)) {
    line = dline;
    col = (uint32_t)d->expr_range.start.column;
  }
  push_sem_diag(EDG_SEM_INTEGER_DIVISION, "bugprone-integer-division", (uint32_t)line, col,
                "result of integer division used in a floating point context; possible loss of precision", NULL);
}

static void tidy_check_expr(an_expr_node_ptr expr, a_boolean is_discarded_top);
static void tidy_check_stmt(a_statement_ptr stmt);
/* Above 0 while a template's instantiation is walked: only the checks that
   clang-tidy also matches there report, the first message at a place winning. */
static int g_in_instance = 0;
static std::vector<a_routine_ptr> g_instances;
static bool tidy_reports_in_instance(const char *check) {
  static const char *const checks[] = {
      "bugprone-signed-bitwise", "hicpp-signed-bitwise", "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access",
      "fuchsia-default-arguments-calls", "llvmlibc-callee-namespace", "readability-identifier-length",
      "cppcoreguidelines-pro-bounds-array-to-pointer-decay",
      "bugprone-parent-virtual-call", "bugprone-compare-pointer-to-member-virtual-function", "misc-const-correctness"};
  for (const char *c : checks) {
    if (strcmp(c, check) == 0) return true;
  }
  return false;
}
static void tidy_check_dynamic_init(a_dynamic_init_ptr d);
static void tidy_check_bindings(a_variable_ptr container);
static void tidy_check_length(a_source_correspondence *sc, const char *what);
/* The structured binding whose initializer is being walked. */
static const a_source_position *g_binding_pos = NULL;

/* The dynamic initializations of `if (int x = f(); ...)`: a declaration that
   is a condition's init-statement has no stmk_init of its own. */
template <class Fn> static void tidy_condition_decls(a_statement_ptr s, Fn fn) {
  if (s == NULL || s->kind != stmk_decl) return;
  for (an_il_entity_list_entry_ptr e = s->variant.decl.entities; e != NULL; e = e->next) {
    if (e->entity.kind != iek_variable || e->entity.ptr == NULL) continue;
    a_variable_ptr v = (a_variable_ptr)e->entity.ptr;
    if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL) fn(v->initializer.dynamic);
  }
}
static void tidy_check_local_types(a_scope_ptr scope);
static void tidy_check_loop(a_statement_ptr s);
static std::unordered_set<const void *> g_range_vars;

#define is_trivially_copyable_type(t) tidy_trivially_copyable(t)

/* ---- Body analysis: which variables a function may modify, whom it calls ---- */

static a_boolean tidy_is_conversion(an_expr_operator_kind k) {
  return k == eok_cast || k == eok_lvalue_cast || k == eok_ref_cast || k == eok_lvalue_adjust ||
         k == eok_class_rvalue_adjust || k == eok_base_class_cast || k == eok_reference_to ||
         k == eok_ref_indirect || k == eok_parens;
}

/* The variable an expression is, behind conversions and copies. */
static a_variable_ptr tidy_variable_of(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_variable) return e->variant.variable.ptr;
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               e->variant.init.dynamic_init->kind == dik_constructor) {
      e = e->variant.init.dynamic_init->variant.constructor.args;
    } else if (e->kind == enk_operation && tidy_is_conversion(e->variant.operation.kind)) {
      e = e->variant.operation.operands;
    } else if (e->kind == enk_operation && e->compiler_generated &&
               e->variant.operation.kind == eok_dot_member_call && e->variant.operation.operands != NULL &&
               e->variant.operation.operands->kind == enk_routine &&
               e->variant.operation.operands->variant.routine.ptr->special_kind == sfk_conversion) {
      e = e->variant.operation.operands->next; /* an implicit `operator T()` */
    } else {
      break;
    }
  }
  return NULL;
}

/* Variables that may be written, moved from, or bound to something that can
   write them.  Anything not understood counts as a modification. */
static a_boolean tidy_is_class(a_type_ptr t);
static a_boolean tidy_class_has_move_ctor(a_type_ptr type);
static a_boolean tidy_moves_implicitly(a_type_ptr type);

static a_boolean tidy_is_lambda_class(a_type_ptr t);

/* make_shared and make_unique cannot call a constructor that is not public. */
static void tidy_note_private_new(an_expr_node_ptr expr) {
  a_new_delete_supplement_ptr nd = expr->variant.new_delete;
  a_dynamic_init_ptr di = nd->is_new ? nd->dynamic_init : NULL;
  a_line_number line = 0;
  if (di != NULL && di->kind == dik_constructor && di->variant.constructor.ptr != NULL &&
      (di->variant.constructor.ptr->source_corresp.access == as_private ||
       di->variant.constructor.ptr->source_corresp.access == as_protected) &&
      tidy_in_primary(&expr->expr_range.start, &line)) {
    push_sem_diag(EDG_SEM_PLAIN, "@private-new", (uint32_t)line, (uint32_t)expr->expr_range.start.column, "", NULL);
  }
}

/* The lambda an `auto` variable of a template's definition holds: EDG leaves
   the variable's type to the instantiations. */
static a_lambda_ptr tidy_lambda_of(a_variable_ptr v, int depth = 0) {
  if (v == NULL || depth > 8 || v->init_kind != initk_dynamic || v->initializer.dynamic == NULL ||
      v->initializer.dynamic->kind != dik_expression) {
    return NULL;
  }
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind == tk_pointer && (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference)) {
    t = skip_typerefs(t->variant.pointer.type);
  }
  if (t->kind != tk_template_param) return NULL;
  an_expr_node_ptr x = v->initializer.dynamic->variant.expression;
  while (x != NULL && x->kind == enk_operation && x->variant.operation.operands != NULL &&
         x->variant.operation.operands->next == NULL &&
         (tidy_is_conversion(x->variant.operation.kind) || x->variant.operation.kind == eok_reference_to ||
          x->variant.operation.kind == eok_address_of)) {
    x = x->variant.operation.operands;
  }
  if (x == NULL) return NULL;
  if (x->kind == enk_lambda) return x->variant.init.source.lambda;
  return x->kind == enk_variable ? tidy_lambda_of(x->variant.variable.ptr, depth + 1) : NULL;
}

struct TidyMutation {
  std::unordered_set<const void *> mutated;
  std::unordered_set<const void *> referenced; /* every variable named */
  std::vector<a_routine_ptr> callees;
  std::vector<a_variable_ptr> declared;
  std::unordered_set<const void *> initialized; /* by a statement */
  std::unordered_map<const void *, int> uses;
  std::unordered_set<const void *> pointee;    /* pointers written through */
  std::unordered_map<const void *, a_variable_ptr> earlier; /* `a` for b in `int a, b;` */
  /* A local `T &r = v;`: v is written only if r is. */
  std::vector<std::pair<const void *, const void *>> aliases;
  a_boolean leaves = FALSE; /* return, break, goto, throw */
  /* A lambda body that could not be read: it may write any static. */
  a_boolean unread_lambda = FALSE;
  /* Where a variable is copied from, outside any loop. */
  std::unordered_map<const void *, an_expr_node_ptr> copied;
  int loops = 0;
  a_boolean by_value = FALSE; /* the function returns no reference */
  /* `v[i]` through the non-const operator writes v only if the result is
     written (performance-unnecessary-copy-initialization). */
  a_boolean const_overloads = FALSE;

  /* A non-const method that has a const twin, as `front` and `operator[]`. */
  static a_boolean has_const_twin(a_routine_ptr r) {
    if (r == NULL || !r->source_corresp.is_class_member) return FALSE;
    a_routine_type_supplement_ptr x = skip_typerefs(r->type)->variant.routine.extra_info;
    if (x->this_class == NULL || ((x->this_qualifiers | x->qualifiers) & TQ_CONST) != 0) return FALSE;
    a_class_type_supplement_ptr supp = class_type_supp((a_type_ptr)parent_class_of(r));
    if (supp == NULL || supp->assoc_scope == NULL) return FALSE;
    const char *name = tidy_name(&r->source_corresp);
    for (a_routine_ptr o = supp->assoc_scope->routines; o != NULL; o = o->next) {
      a_routine_type_supplement_ptr y = skip_typerefs(o->type)->variant.routine.extra_info;
      if (o == r || o->special_kind != r->special_kind || ((y->this_qualifiers | y->qualifiers) & TQ_CONST) == 0) continue;
      if (r->special_kind == sfk_operator) {
        if (o->variant.opname_kind == r->variant.opname_kind) return TRUE;
      } else {
        const char *n = tidy_name(&o->source_corresp);
        if (name != NULL && n != NULL && strcmp(name, n) == 0) return TRUE;
      }
    }
    return FALSE;
  }

  /* `a` is copied by `r`, a copy constructor or copy assignment. */
  void note_copy(a_routine_ptr r, an_expr_node_ptr a) {
    if (loops != 0 || r == NULL || a == NULL || (a->next != NULL && !a->next->compiler_generated) ||
        !r->source_corresp.is_class_member ||
        (r->special_kind != sfk_constructor &&
         !(r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign))) return;
    a_param_type_ptr p = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    a_type_ptr t = p != NULL ? skip_typerefs(p->type) : NULL;
    if (t == NULL || t->kind != tk_pointer || !t->variant.pointer.is_reference ||
        t->variant.pointer.is_rvalue_reference ||
        skip_typerefs(t->variant.pointer.type) != skip_typerefs((a_type_ptr)parent_class_of(r))) return;
    an_expr_node_ptr o = a;
    while (o->kind == enk_operation && o->variant.operation.operands != NULL &&
           (tidy_is_conversion(o->variant.operation.kind) || o->variant.operation.kind == eok_reference_to ||
            o->variant.operation.kind == eok_address_of || o->variant.operation.kind == eok_ref_indirect)) {
      o = o->variant.operation.operands;
    }
    if (o->kind == enk_variable && o->variant.variable.ptr != NULL) copied[o->variant.variable.ptr] = o;
  }

  /* A pointer or reference through which the caller can write. */
  static a_boolean mutable_indirection(a_type_ptr t) {
    return t != NULL && skip_typerefs(t)->kind == tk_pointer && !const_target(t);
  }

  static a_boolean const_target(a_type_ptr t) {
    if (t == NULL) return FALSE;
    t = skip_typerefs(t);
    if (t->kind != tk_pointer) return FALSE;
    a_type_ptr p = t->variant.pointer.type;
    while (p != NULL && skip_typerefs(p)->kind == tk_array) p = skip_typerefs(p)->variant.array.element_type;
    return p != NULL && (f_get_type_qualifiers(p, FALSE) & TQ_CONST) != 0;
  }

  void constant(a_constant_ptr c) {
    if (c == NULL) return;
    if (c->kind == ck_dynamic_init) {
      dinit(c->variant.dynamic_init.ptr);
    } else if (c->kind == ck_aggregate) {
      for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) constant(e);
    }
  }

  void lambda(a_lambda_ptr l) {
    if (l == NULL) return;
    for (a_lambda_capture_ptr c = l->capture_list; c != NULL; c = c->next) {
      if (c->is_init_capture) {
        dinit(c->captured.initializer);
      } else if (!c->is_indirect_init_capture && c->captured.variable != NULL) {
        /* clang-tidy takes a lambda holding `this` to write the object. */
        if (c->captured.variable->is_this_parameter) g_body_mutates_this = TRUE;
        referenced.insert(c->captured.variable);
        if (c->capture_by_reference) mutated.insert(c->captured.variable);
        pointee.insert(c->captured.variable); /* the body may write through it */
      }
    }
  }

  /* A lambda's body may write a static without capturing it. */
  void statics_written(a_lambda_ptr l) {
    statics_written(l != NULL && !l->is_generic ? l->lambda_routine : NULL);
  }

  void statics_written(a_routine_ptr r) {
    a_scope_ptr f = r != NULL && r->defined && r->function_def_number != NULL_function_def_number
                        ? scope_for_routine_or_null(r) : NULL;
    if (f == NULL) {
      unread_lambda = TRUE;
      return;
    }
    const a_boolean this_was = g_body_mutates_this;
    TidyMutation inner;
    if (f->assoc_block != NULL) inner.stmt(f->assoc_block);
    inner.settle();
    g_body_mutates_this = this_was;
    auto is_static = [](const void *v) {
      return static_cast<const a_variable *>(v)->storage_class == sc_static;
    };
    for (const void *v : inner.mutated) if (is_static(v)) mutated.insert(v);
    for (const void *v : inner.pointee) if (is_static(v)) pointee.insert(v);
    unread_lambda |= inner.unread_lambda;
  }

  /* The argument of a `T &&` parameter deduced as an lvalue reference is
     written only if the instantiation writes the parameter, as in
     clang-tidy.  Says whether `a` is such an argument, and walks it. */
  bool forwarded(a_routine_ptr r, a_param_type_ptr pt, int index, an_expr_node_ptr a) {
    if (r == NULL || !r->is_template_function || pt == NULL || a->kind != enk_operation ||
        a->variant.operation.kind != eok_reference_to) {
      return false;
    }
    a_type_ptr t = skip_typerefs(pt->type);
    if (t->kind != tk_pointer || !t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference ||
        const_target(pt->type)) {
      return false;
    }
    bool deduced = false;
    for (a_template_arg_ptr g = r->template_arg_list; g != NULL && !deduced; g = g->next) {
      if (g->kind != tak_type || g->variant.type == NULL) continue;
      a_type_ptr gt = skip_typerefs(g->variant.type);
      deduced = gt->kind == tk_pointer && gt->variant.pointer.is_reference &&
                skip_typerefs(gt->variant.pointer.type) == skip_typerefs(t->variant.pointer.type);
    }
    if (!deduced) return false;
    /* clang-tidy takes a pointer bound to `T &&` to be written through. */
    an_expr_node_ptr bound = a->variant.operation.operands;
    if (bound != NULL && bound->kind == enk_variable && bound->variant.variable.ptr != NULL &&
        mutable_indirection(bound->variant.variable.ptr->type)) {
      pointee.insert(bound->variant.variable.ptr);
    }
    static std::map<std::pair<const void *, int>, std::pair<bool, bool>> seen;
    static const void *of = NULL;
    if (of != il_header.primary_scope) {
      of = il_header.primary_scope;
      seen.clear();
    }
    const std::pair<const void *, int> key(r, index);
    auto it = seen.find(key);
    if (it == seen.end()) {
      a_scope_ptr f = r->defined && r->function_def_number != NULL_function_def_number
                          ? scope_for_routine_or_null(r) : NULL;
      if (f == NULL) return false;
      a_variable_ptr p = f->variant.routine.parameters;
      for (int i = 0; p != NULL; p = p->next) {
        if (!p->is_this_parameter && i++ == index) break;
      }
      if (p == NULL) return false;
      seen[key] = {false, false}; /* a recursion adds nothing */
      const a_boolean this_was = g_body_mutates_this;
      TidyMutation inner;
      if (f->assoc_block != NULL) inner.stmt(f->assoc_block);
      for (a_constructor_init_ptr ci = f->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
        inner.dinit(ci->initializer);
      }
      inner.settle();
      g_body_mutates_this = this_was;
      seen[key] = {inner.mutated.count(p) != 0, inner.pointee.count(p) != 0};
      it = seen.find(key);
    }
    expr(a->variant.operation.operands, it->second.first);
    an_expr_node_ptr o = a->variant.operation.operands;
    if (it->second.second && o != NULL && o->kind == enk_variable && o->variant.variable.ptr != NULL) {
      pointee.insert(o->variant.variable.ptr);
    }
    return true;
  }

  void arguments(a_routine_ptr r, an_expr_node_ptr a) {
    a_type_ptr ft = r != NULL ? skip_typerefs(r->type) : NULL;
    a_param_type_ptr pt = ft != NULL && ft->kind == tk_routine ? ft->variant.routine.extra_info->param_type_list : NULL;
    for (int i = 0; a != NULL; a = a->next, ++i, pt = pt != NULL ? pt->next : NULL) {
      if (!forwarded(r, pt, i, a)) expr(a, !(const_overloads && pt != NULL && const_target(pt->type)));
      /* Not a forwarding reference, whose callee is looked into instead. */
      if (pt != NULL && (r == NULL || r->template_arg_list == NULL)) converted_to_rvalue(pt->type, a);
    }
  }

  /* clang-tidy takes `T &&` bound to a number made of `v` to bind `v`. */
  void converted_to_rvalue(a_type_ptr param, an_expr_node_ptr a) {
    a_type_ptr t = skip_typerefs(param);
    if (t->kind != tk_pointer || !t->variant.pointer.is_rvalue_reference) return;
    a_type_ptr u = skip_typerefs(t->variant.pointer.type);
    if (u->kind != tk_integer && u->kind != tk_float && u->kind != tk_pointer) return;
    bool cast = false;
    for (int guard = 0; a != NULL && guard < 16; ++guard) {
      if (a->kind == enk_temp_init && a->variant.init.dynamic_init != NULL &&
          a->variant.init.dynamic_init->kind == dik_expression) {
        a = a->variant.init.dynamic_init->variant.expression;
      } else if (a->kind == enk_object_lifetime) {
        a = a->variant.object_lifetime.expr;
      } else if (a->kind == enk_operation && a->variant.operation.operands != NULL &&
                 (tidy_is_conversion(a->variant.operation.kind) || a->variant.operation.kind == eok_reference_to)) {
        cast |= tidy_is_conversion(a->variant.operation.kind);
        a = a->variant.operation.operands;
      } else {
        break;
      }
    }
    if (cast && a != NULL && a->kind == enk_variable && a->variant.variable.ptr != NULL) {
      mutated.insert(a->variant.variable.ptr);
    }
  }

  static bool is_std_forward(a_routine_ptr r) {
    const char *name = tidy_name(&r->source_corresp);
    if (name == NULL || strcmp(name, "forward") != 0 || r->source_corresp.is_class_member) return false;
    a_namespace_ptr n = r->source_corresp.parent_scope != NULL && r->source_corresp.parent_scope->kind == sck_namespace
                            ? r->source_corresp.parent_scope->variant.assoc_namespace : NULL;
    const char *ns = n != NULL ? tidy_name(&n->source_corresp) : NULL;
    return ns != NULL && strcmp(ns, "std") == 0;
  }

  void dinit(a_dynamic_init_ptr d) {
    if (d == NULL) return;
    switch (d->kind) {
      case dik_expression:
      case dik_class_result_via_ctor:
        expr(d->variant.expression, TRUE);
        break;
      case dik_constructor:
        if (d->variant.constructor.ptr != NULL) callees.push_back(d->variant.constructor.ptr);
        note_copy(d->variant.constructor.ptr, d->variant.constructor.args);
        arguments(d->variant.constructor.ptr, d->variant.constructor.args);
        break;
      case dik_bitwise_copy:
        expr(d->variant.bitwise_copy.source, FALSE);
        break;
      case dik_lambda:
        lambda(d->variant.constant.lambda);
        constant(d->variant.constant.ptr);
        break;
      case dik_constant: /* also a lambda with no captures */
      case dik_nonconstant_aggregate:
        lambda(d->variant.constant.lambda);
        constant(d->variant.constant.ptr);
        break;
      default:
        break;
    }
  }

  /* `w`: the location or pointer `e` designates may be written through. */
  void expr(an_expr_node_ptr e, a_boolean w) {
    if (e == NULL) return;
    switch (e->kind) {
      case enk_variable: {
        a_variable_ptr v = e->variant.variable.ptr;
        if (v == NULL) return;
        referenced.insert(v);
        ++uses[v];
        a_type_ptr t = skip_typerefs(v->type);
        const a_boolean is_ref = t->kind == tk_pointer && (t->variant.pointer.is_reference ||
                                                          t->variant.pointer.is_rvalue_reference);
        if (w && (e->is_lvalue || e->is_xvalue || is_ref)) mutated.insert(v);
        if (w && !is_ref && t->kind == tk_pointer) pointee.insert(v);
        return;
      }
      case enk_temp_init:
        dinit(e->variant.init.dynamic_init);
        return;
      case enk_lambda:
        statics_written(e->variant.init.source.lambda);
        dinit(e->variant.init.dynamic_init);
        return;
      case enk_object_lifetime:
        expr(e->variant.object_lifetime.expr, w);
        return;
      case enk_new_delete: {
        a_new_delete_supplement_ptr nd = e->variant.new_delete;
        if (nd == NULL) return;
        tidy_note_private_new(e);
        for (an_expr_node_ptr a = nd->arg; a != NULL; a = a->next) expr(a, nd->is_new);
        dinit(nd->dynamic_init);
        expr(nd->number_of_elements, FALSE);
        return;
      }
      case enk_throw:
        leaves = TRUE;
        if (e->variant.throw_info != NULL) dinit(e->variant.throw_info->dynamic_init);
        return;
      case enk_condition:
        if (e->variant.condition != NULL) {
          stmt(e->variant.condition->initialization);
          tidy_condition_decls(e->variant.condition->initialization, [&](a_dynamic_init_ptr d) {
            if (d->variable != NULL) initialized.insert(d->variable);
            dinit(d);
          });
          a_dynamic_init_ptr cd = e->variant.condition->dynamic_init;
          if (cd != NULL && cd->variable != NULL && !cd->variable->compiler_generated) {
            declared.push_back(cd->variable);
            initialized.insert(cd->variable);
          }
          dinit(cd);
          expr(e->variant.condition->expr, w);
        }
        return;
      case enk_statement:
        stmt(e->variant.statement);
        return;
      case enk_operation:
        break;
      default:
        return;
    }
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr ops = e->variant.operation.operands;
    if (ops == NULL) return;
    if ((op == eok_call || op == eok_dot_member_call || op == eok_points_to_member_call) &&
        ops->kind == enk_routine && ops->variant.routine.ptr != NULL) {
      callees.push_back(ops->variant.routine.ptr);
      /* clang-tidy takes any `->` through a unique_ptr as a write to it. */
      a_routine_ptr r = ops->variant.routine.ptr;
      if (r->special_kind == sfk_operator && r->variant.opname_kind == onk_arrow && r->source_corresp.is_class_member &&
          ops->next != NULL) {
        const char *cls = tidy_name(&parent_class_of(r)->source_corresp);
        an_expr_node_ptr o = ops->next;
        while (o != NULL && o->kind == enk_operation && o->variant.operation.operands != NULL &&
               (tidy_is_conversion(o->variant.operation.kind) || o->variant.operation.kind == eok_address_of ||
                o->variant.operation.kind == eok_reference_to || o->variant.operation.kind == eok_ref_indirect ||
                /* `v.p->x` writes `v` too. */
                o->variant.operation.kind == eok_dot_field)) {
          o = o->variant.operation.operands;
        }
        if (cls != NULL && strcmp(cls, "unique_ptr") == 0 && o != NULL && o->kind == enk_variable) {
          mutated.insert(o->variant.variable.ptr);
        } else if (cls != NULL && strcmp(cls, "unique_ptr") == 0 && o != NULL && o->kind == enk_operation &&
                   o->variant.operation.kind == eok_points_to_field && o->variant.operation.operands != NULL) {
          a_variable_ptr self = tidy_variable_of(o->variant.operation.operands);
          if (self != NULL && self->is_this_parameter) pointee.insert(self);
        }
      }
    }
    if ((op == eok_call || op == eok_dot_member_call || op == eok_points_to_member_call) &&
        ops->kind == enk_routine && ops->variant.routine.ptr != NULL && ops->next != NULL) {
      a_routine_ptr r = ops->variant.routine.ptr;
      an_expr_node_ptr a = ops->next;
      /* std::forward hands on its argument. */
      if (a->next == NULL && a->kind == enk_operation && a->variant.operation.kind == eok_reference_to &&
          is_std_forward(r)) {
        expr(a->variant.operation.operands, w);
        return;
      }
      if (op != eok_call) { /* the object comes first */
        expr(a, const_overloads && has_const_twin(r) ? w : TRUE);
        a = a->next;
      }
      note_copy(r, a);
      arguments(r, a);
      return;
    }
    const a_boolean through = w && (e->is_lvalue || e->is_xvalue);
    a_type_ptr rt = e->type ? skip_typerefs(e->type) : NULL;
    const a_boolean ptr_result = rt != NULL && rt->kind == tk_pointer;
    /* `p++`, `p = q` and `p += n` change the pointer, not what it points at. */
    if ((op == eok_assign || op == eok_padd_assign || op == eok_psubtract_assign || op == eok_post_incr ||
         op == eok_post_decr || op == eok_pre_incr || op == eok_pre_decr) &&
        ops->kind == enk_variable && ops->variant.variable.ptr != NULL &&
        skip_typerefs(ops->variant.variable.ptr->type)->kind == tk_pointer &&
        !skip_typerefs(ops->variant.variable.ptr->type)->variant.pointer.is_reference &&
        !skip_typerefs(ops->variant.variable.ptr->type)->variant.pointer.is_rvalue_reference) {
      a_variable_ptr v = ops->variant.variable.ptr;
      referenced.insert(v);
      ++uses[v];
      mutated.insert(v);
      if (w) pointee.insert(v);
      for (an_expr_node_ptr o = ops->next; o != NULL; o = o->next) expr(o, TRUE);
      return;
    }
    switch (op) {
      case eok_reference_to:
        /* `T *const &` hands the pointer, and what it points at, on. */
        {
          a_variable_ptr v = tidy_variable_of(ops);
          if (v != NULL && mutable_indirection(v->type) && mutable_indirection(ops->type)) pointee.insert(v);
        }
        expr(ops, w && !const_target(e->type));
        return;
      case eok_address_of:
        expr(ops, w && !const_target(e->type));
        return;
      case eok_array_to_pointer:
        /* A decayed array can be written through, whatever it is used for. */
        expr(ops, !const_target(e->type));
        return;
      case eok_eq:
      case eok_ne:
      case eok_gt:
      case eok_lt:
      case eok_ge:
      case eok_le:
      case eok_pdiff:
      case eok_bool_cast:
        for (an_expr_node_ptr o = ops; o != NULL; o = o->next) expr(o, FALSE);
        return;
      case eok_shiftl:
        /* In a template's prototype `stream << x` is left an operator, which
           writes the stream and never `x`. */
        expr(ops, w);
        if (ops->next != NULL) expr(ops->next, FALSE);
        return;
      case eok_padd:
      case eok_psubtract:
        for (an_expr_node_ptr o = ops; o != NULL; o = o->next) expr(o, w && !const_target(e->type));
        return;
      case eok_cast:
      case eok_lvalue_cast:
      case eok_ref_cast:
      case eok_lvalue_adjust:
      case eok_class_rvalue_adjust:
      case eok_base_class_cast:
      case eok_derived_class_cast:
      case eok_dynamic_cast:
      case eok_ref_dynamic_cast:
      case eok_parens: {
        a_boolean cw = ptr_result && !e->is_lvalue ? w && !const_target(e->type) : through;
        if ((e->is_lvalue || e->is_xvalue) &&
            (f_get_type_qualifiers(e->type, FALSE) & TQ_CONST) != 0) cw = FALSE;
        if (rt != NULL && rt->kind == tk_void) cw = FALSE;
        /* `&x` turned into `const void *`: clang-tidy gives up on it. */
        if (ptr_result && skip_typerefs(rt->variant.pointer.type)->kind == tk_void && ops->kind == enk_operation &&
            ops->variant.operation.kind == eok_address_of) {
          cw = TRUE;
        }
        /* So does one to a pointer that can write. */
        if (e->is_static_cast && ptr_result && !e->is_lvalue && !const_target(e->type)) cw = TRUE;
        /* A written cast to a non-const reference counts as a write. */
        if (e->is_static_cast && (e->is_lvalue || e->is_xvalue) &&
            (f_get_type_qualifiers(e->type, FALSE) & TQ_CONST) == 0) cw = TRUE;
        /* So does any written cast of a pointer to a pointer that can write,
           or to a type only an instantiation knows. */
        if (op != eok_parens && !e->compiler_generated && !e->is_lvalue && !e->is_xvalue && rt != NULL &&
            skip_typerefs(ops->type)->kind == tk_pointer &&
            (ptr_result ? !const_target(e->type) : rt->kind == tk_template_param)) {
          cw = TRUE;
        }
        expr(ops, cw);
        return;
      }
      case eok_subscript:
        /* `a[i]` reaches into the array without letting it decay. */
        for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
          const a_boolean decayed = o->kind == enk_operation && o->variant.operation.kind == eok_array_to_pointer;
          expr(decayed ? o->variant.operation.operands : o, through);
        }
        return;
      case eok_dot_field:
      case eok_points_to_field: {
        a_field_ptr f = ops->next != NULL && ops->next->kind == enk_field ? ops->next->variant.field.ptr : NULL;
        a_type_ptr ft = f != NULL ? skip_typerefs(f->type) : NULL;
        /* clang-tidy takes writing through a reference member to write the
           object (and writing a `mutable` one, too). */
        const a_boolean is_ref = ft != NULL && ft->kind == tk_pointer &&
                                 (ft->variant.pointer.is_reference || ft->variant.pointer.is_rvalue_reference);
        expr(ops, is_ref ? w : through);
        return;
      }
      case eok_indirect:
      case eok_ref_indirect:
      case eok_pm_field:
      case eok_pm_points_to_field:
        for (an_expr_node_ptr o = ops; o != NULL; o = o->next) expr(o, through);
        return;
      case eok_comma:
        expr(ops, FALSE);
        expr(ops->next, w);
        return;
      case eok_question:
        expr(ops, FALSE);
        for (an_expr_node_ptr o = ops->next; o != NULL; o = o->next) expr(o, w);
        return;
      default:
        /* Calling a lambda of a template's definition does not write it, as in
           clang-tidy. */
        if (op == eok_call && tidy_lambda_of(tidy_variable_of(ops)) != NULL) {
          expr(ops, FALSE);
          for (an_expr_node_ptr o = ops->next; o != NULL; o = o->next) expr(o, TRUE);
          return;
        }
        for (an_expr_node_ptr o = ops; o != NULL; o = o->next) expr(o, TRUE);
        return;
    }
  }

  void stmt(a_statement_ptr s) {
    for (; s != NULL; s = s->next) one(s);
  }

  /* Once the body is walked: a later reference may bind an earlier one. */
  void settle() {
    for (auto a = aliases.rbegin(); a != aliases.rend(); ++a) {
      if (mutated.count(a->first) != 0) mutated.insert(a->second);
    }
  }

  bool alias(a_dynamic_init_ptr d) {
    a_variable_ptr r = d->variable;
    if (r == NULL || d->kind != dik_expression || !mutable_indirection(r->type)) return false;
    a_type_ptr t = skip_typerefs(r->type);
    if (!t->variant.pointer.is_reference && !t->variant.pointer.is_rvalue_reference) return false;
    an_expr_node_ptr e = d->variant.expression;
    if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_reference_to) return false;
    e = e->variant.operation.operands;
    if (e == NULL || e->kind != enk_variable || e->variant.variable.ptr == NULL) return false;
    a_variable_ptr v = e->variant.variable.ptr;
    aliases.emplace_back(r, v);
    expr(e, FALSE);
    return true;
  }

  void one(a_statement_ptr s) {
    const bool loop = s->kind == stmk_while || s->kind == stmk_end_test_while || s->kind == stmk_for ||
                      s->kind == stmk_range_based_for;
    loops += loop;
    walk(s);
    loops -= loop;
  }

  void walk(a_statement_ptr s) {
    switch (s->kind) {
      case stmk_block:
        stmt(s->variant.block.statements);
        break;
      case stmk_expr:
        expr(s->expr, FALSE);
        break;
      case stmk_decl: {
        a_variable_ptr before = NULL;
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          if (en->entity.kind == iek_variable && en->entity.ptr != NULL) {
            declared.push_back((a_variable_ptr)en->entity.ptr);
            if (before != NULL) earlier[en->entity.ptr] = before;
            before = (a_variable_ptr)en->entity.ptr;
            /* The initializer of a lambda with no captures does not lead to its body. */
            a_type_ptr t = skip_typerefs(before->type);
            if (tidy_is_lambda_class(t)) {
              a_scope_ptr cs = class_type_supp(t)->assoc_scope;
              for (a_routine_ptr r = cs != NULL ? cs->routines : NULL; r != NULL; r = r->next) {
                if (r->special_kind == sfk_operator && r->variant.opname_kind == onk_function_call) statics_written(r);
              }
            }
          }
        }
        break;
      }
      case stmk_init:
        if (s->variant.dynamic_init != NULL && s->variant.dynamic_init->variable != NULL) {
          initialized.insert(s->variant.dynamic_init->variable);
        }
        if (s->variant.dynamic_init == NULL || !alias(s->variant.dynamic_init)) dinit(s->variant.dynamic_init);
        break;
      case stmk_return: {
        leaves = TRUE;
        /* `return local;` moves from a class that can be moved. */
        a_dynamic_init_ptr rd = s->variant.return_dynamic_init;
        an_expr_node_ptr re = s->expr;
        if (rd != NULL && rd->kind == dik_constructor) re = rd->variant.constructor.args;
        if (rd != NULL && rd->kind == dik_bitwise_copy) re = rd->variant.bitwise_copy.source;
        if (rd != NULL && rd->kind == dik_expression) re = rd->variant.expression;
        while (re != NULL && re->kind == enk_operation && re->variant.operation.operands != NULL &&
               (tidy_is_conversion(re->variant.operation.kind) || re->variant.operation.kind == eok_reference_to ||
                re->variant.operation.kind == eok_address_of || re->variant.operation.kind == eok_ref_indirect)) {
          re = re->variant.operation.operands;
        }
        if (re != NULL && re->kind == enk_variable && re->variant.variable.ptr != NULL) {
          a_type_ptr rt = skip_typerefs(re->variant.variable.ptr->type);
          if (tidy_is_class(rt) && (tidy_class_has_move_ctor(rt) || tidy_moves_implicitly(rt))) mutated.insert(re->variant.variable.ptr);
        }
        {
          /* A template's prototype returns a number by naming it, with no
             conversion to show that it is only read. */
          a_type_ptr rt = s->expr != NULL && s->expr->kind == enk_variable && s->expr->type != NULL
                              ? skip_typerefs(s->expr->type) : NULL;
          expr(s->expr, !by_value || rt == NULL || (rt->kind != tk_integer && rt->kind != tk_float));
        }
        dinit(s->variant.return_dynamic_init);
        break;
      }
      case stmk_goto:
        leaves = TRUE; /* also break and continue */
        break;
      case stmk_if:
        expr(s->expr, TRUE);
        stmt(s->variant.if_stmt.then_statement);
        stmt(s->variant.if_stmt.else_statement);
        break;
      case stmk_constexpr_if:
        expr(s->expr, TRUE);
        if (s->variant.constexpr_if != NULL) {
          stmt(s->variant.constexpr_if->then_statement);
          stmt(s->variant.constexpr_if->else_statement);
        }
        break;
      case stmk_while:
      case stmk_end_test_while:
        expr(s->expr, TRUE);
        stmt(s->variant.loop_statement);
        break;
      case stmk_for:
        if (s->variant.for_loop.extra_info != NULL) {
          stmt(s->variant.for_loop.extra_info->initialization);
          expr(s->variant.for_loop.extra_info->increment, FALSE);
        }
        expr(s->expr, TRUE);
        stmt(s->variant.for_loop.statement);
        break;
      case stmk_range_based_for: {
        stmt(s->variant.range_based_for_loop.statement);
        a_range_based_for_loop_ptr x = s->variant.range_based_for_loop.extra_info;
        if (x == NULL) break;
        stmt(x->initialization);
        a_variable_ptr it = x->iterator, range = x->range;
        if (it != NULL && !it->compiler_generated) {
          declared.push_back(it);
          initialized.insert(it);
        }
        if (range == NULL || range->init_kind != initk_dynamic || range->initializer.dynamic == NULL) break;
        /* clang-tidy takes iterating a member to call its non-const begin(). */
        an_expr_node_ptr member = range->initializer.dynamic->kind == dik_expression
                                      ? range->initializer.dynamic->variant.expression : NULL;
        while (member != NULL && member->kind == enk_operation && member->variant.operation.operands != NULL &&
               (tidy_is_conversion(member->variant.operation.kind) ||
                member->variant.operation.kind == eok_points_to_field ||
                member->variant.operation.kind == eok_dot_field)) {
          a_type_ptr mt = member->type;
          if ((member->is_lvalue || member->is_xvalue) && (f_get_type_qualifiers(mt, FALSE) & TQ_CONST) != 0) break;
          member = member->variant.operation.operands;
        }
        if (member != NULL && member->kind == enk_variable && member->variant.variable.ptr != NULL &&
            member->variant.variable.ptr->is_this_parameter) {
          g_body_mutates_this = TRUE;
        }
        a_type_ptr t = it ? skip_typerefs(it->type) : NULL;
        const a_boolean by_ref = t != NULL && t->kind == tk_pointer && !const_target(it->type) &&
                                 (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference);
        a_dynamic_init_ptr d = range->initializer.dynamic;
        if (d->kind == dik_expression) {
          an_expr_node_ptr r = d->variant.expression;
          /* Bound to `auto &&`: what matters is how the elements are used.
             An array bound to a mutable reference counts as written. */
          if (r != NULL && r->kind == enk_operation && r->variant.operation.kind == eok_reference_to) {
            an_expr_node_ptr arr = r->variant.operation.operands;
            expr(arr, by_ref && (mutated.count(it) != 0 ||
                                 (arr != NULL && skip_typerefs(arr->type)->kind == tk_array)));
          } else {
            expr(r, FALSE);
          }
        } else {
          dinit(d);
        }
        break;
      }
      case stmk_switch:
        expr(s->expr, TRUE);
        stmt(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          stmt(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) stmt(h->statement);
        }
        break;
      default:
        expr(s->expr, TRUE);
        break;
    }
  }
};

static a_boolean tidy_is_lambda_class(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->kind != tk_class && t->kind != tk_struct) return FALSE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  return supp != NULL && supp->is_lambda_closure_class;
}

/* ---- Types as clang prints them ---- */

static std::string tidy_type_str(a_type_ptr t, a_boolean desugar, a_boolean *sugared);

static a_boolean tidy_in_std(a_source_correspondence *sc) {
  for (a_scope_ptr s = sc->parent_scope; s != NULL && s->kind == sck_namespace;) {
    a_namespace_ptr ns = s->variant.assoc_namespace;
    if (ns == NULL) break;
    const char *n = tidy_name(&ns->source_corresp);
    if (n != NULL && strcmp(n, "std") == 0) return TRUE;
    s = ns->source_corresp.parent_scope;
  }
  return FALSE;
}

/* A std sequence container built from a size.  Written as
   `std::vector<T>(n, value)`, clang-tidy says nothing: braces would take the
   size for an element (tier2_checks.cc sees the spelling). */
static a_boolean tidy_sized_std_container(a_type_ptr t, a_routine_ptr ctor) {
  const char *n = t != NULL ? tidy_name(&t->source_corresp) : NULL;
  if (n == NULL || !tidy_in_std(&t->source_corresp)) return FALSE;
  if (strcmp(n, "vector") != 0 && strcmp(n, "deque") != 0 && strcmp(n, "list") != 0 &&
      strcmp(n, "forward_list") != 0) {
    return FALSE;
  }
  a_param_type_ptr p = skip_typerefs(ctor->type)->variant.routine.extra_info->param_type_list;
  return p != NULL && skip_typerefs(p->type)->kind == tk_integer;
}

/* Set while a type is printed as a template argument of a function's name,
   where clang writes its namespaces and classes. */
static a_boolean g_qualify_types = FALSE;

static std::string tidy_scope_prefix(a_source_correspondence *sc) {
  std::string prefix;
  for (a_scope_ptr s = sc->parent_scope; s != NULL;) {
    a_source_correspondence *outer = NULL;
    if (s->kind == sck_namespace && s->variant.assoc_namespace != NULL) {
      outer = &s->variant.assoc_namespace->source_corresp;
    } else if (s->kind == sck_class_struct_union && s->variant.assoc_type != NULL) {
      outer = &s->variant.assoc_type->source_corresp;
    } else {
      break;
    }
    const char *n = tidy_name(outer);
    prefix = std::string(n != NULL ? n : "(anonymous namespace)") + "::" + prefix;
    s = outer->parent_scope;
  }
  return prefix;
}

/* The pointer, reference or qualified type, or the name, of `t`.  With
   `desugar`, typedef names are replaced by what they stand for.  `sugared` is
   set when a typedef name was met. */
static std::string tidy_type_str(a_type_ptr t, a_boolean desugar, a_boolean *sugared) {
  if (t == NULL) return "?";
  std::string cv;
  a_boolean via_typedef = FALSE;
  unsigned q = 0;
  while (t->kind == tk_typeref) {
    if (t->source_corresp.name != NULL) {
      if (sugared != NULL) *sugared = TRUE;
      if (!desugar) {
        q |= f_get_type_qualifiers(t, FALSE) & ~f_get_type_qualifiers(t->variant.typeref.type, FALSE);
        std::string n = tidy_name(&t->source_corresp);
        if (tidy_in_std(&t->source_corresp)) n = "std::" + n;
        return ((q & TQ_CONST) ? "const " : "") + std::string((q & TQ_VOLATILE) ? "volatile " : "") + n;
      }
      via_typedef = TRUE;
    }
    q |= t->variant.typeref.qualifiers;
    t = t->variant.typeref.type;
  }
  if (q & TQ_CONST) cv += "const ";
  if (q & TQ_VOLATILE) cv += "volatile ";
  if (t->kind == tk_pointer) {
    std::string s = tidy_type_str(t->variant.pointer.type, desugar, sugared);
    const char *mark = t->variant.pointer.is_rvalue_reference ? "&&"
                       : t->variant.pointer.is_reference ? "&" : "*";
    if (!s.empty() && s.back() != '*' && s.back() != '&') s += ' ';
    s += mark;
    if (q & TQ_CONST) s += "const";
    return s;
  }
  if (t->kind == tk_array) {
    std::string dims;
    while (t->kind == tk_array) {
      char buf[32];
      if (t->variant.array.is_vla || t->variant.array.variant.number_of_elements == 0) {
        snprintf(buf, sizeof(buf), "[]");
      } else {
        snprintf(buf, sizeof(buf), "[%llu]", (unsigned long long)t->variant.array.variant.number_of_elements);
      }
      dims += buf;
      t = skip_typerefs(t->variant.array.element_type);
    }
    return cv + tidy_type_str(t, desugar, sugared) + dims;
  }
  std::string s;
  a_line_number lambda_line = 0;
  if (g_qualify_types && (t->kind == tk_class || t->kind == tk_struct) && class_type_supp(t) != NULL &&
      class_type_supp(t)->is_lambda_closure_class && il_header.primary_source_file != NULL &&
      tidy_in_primary(&t->source_corresp.decl_position, &lambda_line)) {
    std::string file = il_header.primary_source_file->file_name;
    char cwd[4096];
    if (!file.empty() && file[0] != '/' && getcwd(cwd, sizeof(cwd)) != NULL) file = std::string(cwd) + "/" + file;
    s = "(lambda at " + file + ":" + std::to_string((unsigned long)lambda_line) + ":" +
        std::to_string((unsigned)t->source_corresp.decl_position.column) + ")";
  } else if (t->kind == tk_void) {
    s = "void";
  } else if (t->kind == tk_integer && t->variant.integer.bool_type) {
    s = "bool";
  } else if (t->kind == tk_integer && t->variant.integer.wchar_t_type) {
    s = "wchar_t";
  } else if (t->kind == tk_integer && !t->variant.integer.enum_type) {
    switch (t->variant.integer.int_kind) {
      case ik_char: s = "char"; break;
      case ik_signed_char: s = "signed char"; break;
      case ik_unsigned_char: s = "unsigned char"; break;
      case ik_short: s = "short"; break;
      case ik_unsigned_short: s = "unsigned short"; break;
      case ik_int: s = "int"; break;
      case ik_unsigned_int: s = "unsigned int"; break;
      case ik_long: s = "long"; break;
      case ik_unsigned_long: s = "unsigned long"; break;
      case ik_long_long: s = "long long"; break;
      case ik_unsigned_long_long: s = "unsigned long long"; break;
      default: s = "int"; break;
    }
  } else if (t->kind == tk_float) {
    s = t->variant.float_kind == fk_float ? "float" : t->variant.float_kind == fk_double ? "double"
                                                                                        : "long double";
  } else {
    const char *n = tidy_name(&t->source_corresp);
    s = n != NULL ? n : "?";
    if (g_qualify_types && n != NULL && !tidy_in_std(&t->source_corresp)) {
      s = tidy_scope_prefix(&t->source_corresp) + s;
    } else if ((g_qualify_types || !via_typedef) && tidy_in_std(&t->source_corresp)) {
      s = "std::" + s;
    }
    if ((t->kind == tk_class || t->kind == tk_struct) && s.find('<') == std::string::npos) {
      a_class_type_supplement_ptr supp = class_type_supp(t);
      std::vector<std::string> args;
      std::vector<bool> is_default;
      for (a_template_arg_ptr a = supp ? supp->template_arg_list : NULL; a != NULL; a = a->next) {
        if (a->kind != tak_type) {
          if (a->kind == tak_nontype) { args.push_back("?"); is_default.push_back(false); }
          continue;
        }
        a_type_ptr at = a->variant.type ? skip_typerefs(a->variant.type) : NULL;
        const char *an = at ? tidy_name(&at->source_corresp) : NULL;
        is_default.push_back(an != NULL && !args.empty() && tidy_in_std(&at->source_corresp) &&
                             (strncmp(an, "allocator", 9) == 0 || strncmp(an, "char_traits", 11) == 0 ||
                              strncmp(an, "less", 4) == 0 || strncmp(an, "hash", 4) == 0 ||
                              strncmp(an, "equal_to", 8) == 0 || strncmp(an, "default_delete", 14) == 0));
        args.push_back(tidy_type_str(a->variant.type, desugar, sugared));
      }
      while (!args.empty() && is_default.back()) { args.pop_back(); is_default.pop_back(); }
      if (!args.empty()) {
        s += '<';
        for (size_t i = 0; i < args.size(); ++i) s += (i ? ", " : "") + args[i];
        s += '>';
      }
    }
  }
  return cv + s;
}

/* "'T'" or "'T' (aka 'U')". */
static a_type_ptr tidy_operand_sugar(an_expr_node_ptr e, a_type_ptr t, int depth);
static std::string tidy_quoted_type(a_type_ptr t) {
  a_boolean sugared = FALSE;
  std::string s = "'" + tidy_type_str(t, FALSE, &sugared) + "'";
  if (sugared && s != "'__float128'") { /* a builtin of its own to clang */
    std::string d = "'" + tidy_type_str(t, TRUE, NULL) + "'";
    if (d != s) s += " (aka " + d + ")";
  }
  return s;
}

static void tidy_check_dynamic_init(a_dynamic_init_ptr d);
static void tidy_ctor_hooks(a_dynamic_init_ptr d);

/* Where the initializer-list element being walked starts. */
static const a_source_position *g_element_pos = NULL;

/* The run-time parts of a braced initializer. */
static std::string tidy_qualified_name(const a_source_correspondence *s);
static void tidy_report(a_source_position *pos, const char *check, const char *msg, const char *entity = NULL);
/* What UseAssignment writes after `=` for a field of this type; `{}` otherwise. */
static std::string tidy_zero_literal(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->kind == tk_pointer) return "nullptr";
  if (t->kind == tk_float) {
    const a_float_kind f = t->variant.float_kind;
    return f == fk_float ? "0.0F" : f == fk_long_double ? "0.0L" : "0.0";
  }
  if (t->kind != tk_integer) return "{}";
  if (t->variant.integer.bool_type) return "false";
  if (t->variant.integer.enum_type) return "{}";
  if (t->variant.integer.wchar_t_type || t->variant.integer.char8_t_type || t->variant.integer.char16_t_type ||
      t->variant.integer.char32_t_type) {
    return "0";
  }
  switch (t->variant.integer.int_kind) {
    case ik_unsigned_char: case ik_unsigned_short: case ik_unsigned_int: return "0U";
    case ik_long: return "0L";
    case ik_unsigned_long: return "0UL";
    case ik_long_long: return "0LL";
    case ik_unsigned_long_long: return "0ULL";
    default: return "0";
  }
}
/* The array size every arm of a (nested) conditional's literals has, else 0. */
static a_targ_size_t tidy_literal_size(an_expr_node_ptr e) {
  e = tidy_as_written(e);
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr != NULL && e->variant.constant.ptr->expr != NULL &&
      e->variant.constant.ptr->expr->kind == enk_operation) {
    e = e->variant.constant.ptr->expr;
  }
  if (e == NULL || e->kind != enk_operation) return 0;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (e->variant.operation.kind == eok_array_to_pointer) {
    /* A literal, or a named array of one size in both arms. */
    return o != NULL && (o->kind == enk_constant || o->kind == enk_variable) ? skip_typerefs(o->type)->size : 0;
  }
  if (e->variant.operation.kind != eok_question || o == NULL || o->next == NULL || o->next->next == NULL) return 0;
  const a_targ_size_t a = tidy_literal_size(o->next);
  return a == tidy_literal_size(o->next->next) ? a : 0;
}

/* An array that turns into a pointer, other than to be subscripted or cast. */
static void tidy_report_decay(an_expr_node_ptr o) {
  an_expr_node_ptr w = tidy_as_written(o);
  /* Arms of one type stay arrays, so clang decays a whole conditional where
     EDG decays each literal; it excuses one of two plain literals. */
  if (w != NULL && w->kind == enk_operation && w->variant.operation.kind == eok_question &&
      tidy_literal_size(w) != 0) {
    an_expr_node_ptr arm = w->variant.operation.operands->next;
    for (; arm != NULL; arm = arm->next) {
      an_expr_node_ptr a = tidy_as_written(arm);
      if (a != NULL && a->kind == enk_operation && a->variant.operation.kind == eok_question) {
        tidy_report(&w->expr_range.start, "cppcoreguidelines-pro-bounds-array-to-pointer-decay",
                    "do not implicitly decay an array into a pointer; consider using gsl::array_view or an explicit cast instead");
        break;
      }
    }
  }
  /* A static array's decay is folded into its address, which keeps it. */
  if (w != NULL && w->kind == enk_constant && w->variant.constant.ptr != NULL && w->expr_range.start.seq != 0) {
    an_expr_node_ptr folded = w->variant.constant.ptr->expr;
    if (folded != NULL && folded->kind == enk_operation && folded->variant.operation.kind == eok_array_to_pointer) {
      w = folded;
    }
  }
  if (w != NULL && w->kind == enk_operation && w->variant.operation.kind == eok_array_to_pointer &&
      w->variant.operation.operands != NULL && w->variant.operation.operands->kind != enk_constant) {
    an_expr_node_ptr a = w->variant.operation.operands;
    /* A member named without `this->` has no range of its own. */
    tidy_report(a->expr_range.start.seq != 0 ? &a->expr_range.start : &a->position,
                "cppcoreguidelines-pro-bounds-array-to-pointer-decay",
                "do not implicitly decay an array into a pointer; consider using gsl::array_view or an explicit cast instead");
  }
}

static void tidy_check_constant(a_constant_ptr c) {
  if (c == NULL) return;
  /* A folded constexpr call keeps what was written as its backing expression. */
  if (c->expr != NULL && c->expr->kind != enk_constant && c->expr->kind != enk_temp_init) {
    tidy_report_decay(c->expr);
    tidy_check_expr(c->expr, FALSE);
  }
  if (c->kind == ck_dynamic_init) {
    const a_source_position *outer = g_element_pos;
    g_element_pos = &c->source_corresp.decl_position;
    tidy_check_dynamic_init(c->variant.dynamic_init.ptr);
    g_element_pos = outer;
  } else if (c->kind == ck_aggregate && c->variant.aggregate.has_dynamic_init_component) {
    for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) tidy_check_constant(e);
  }
}

static void tidy_check_dynamic_init(a_dynamic_init_ptr d) {
  if (d == NULL) return;
  switch (d->kind) {
    case dik_expression:
    case dik_class_result_via_ctor:
      tidy_report_decay(d->variant.expression);
      tidy_check_expr(d->variant.expression, FALSE);
      break;
    case dik_constructor: {
      tidy_ctor_hooks(d);
      /* Check cppcoreguidelines-slicing on Base(derived_obj) copy/move construction */
      a_routine_ptr ctor = d->variant.constructor.ptr;
      a_type_ptr tgt_cls = (ctor && ctor->source_corresp.is_class_member)
                               ? parent_class_of(ctor)
                               : NULL;
      for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
        if (tgt_cls != NULL) {
          an_expr_node_ptr inner = a;
          for (int guard = 0; inner && guard < 16; ++guard) {
            if (inner->kind == enk_operation &&
                inner->variant.operation.kind != eok_call &&
                inner->variant.operation.operands != NULL) {
              inner = inner->variant.operation.operands;
              continue;
            }
            if (inner->kind == enk_object_lifetime && inner->variant.object_lifetime.expr) {
              inner = inner->variant.object_lifetime.expr;
              continue;
            }
            break;
          }
          a_type_ptr at = inner ? skip_typerefs(inner->type) : NULL;
          if (at && at->kind == tk_pointer) {
            at = skip_typerefs(at->variant.pointer.type);
          }
          if (at && is_derived_from(at, tgt_cls)) {
            a_line_number sline = 0;
            uint32_t scol = 0;
            if (inner && tidy_in_primary(&inner->expr_range.start, &sline)) {
              scol = (uint32_t)inner->expr_range.start.column;
            } else if (tidy_in_primary(&a->expr_range.start, &sline)) {
              scol = (uint32_t)a->expr_range.start.column;
            }
            if (sline > 0) {
              push_sem_diag(EDG_SEM_SLICING, "cppcoreguidelines-slicing",
                            (uint32_t)sline, scol,
                            "slicing object from derived type to base type", NULL);
            }
          }
        }
        tidy_report_decay(a);
        tidy_check_expr(a, FALSE);
      }
      break;
    }
    case dik_bitwise_copy:
      if (d->variant.bitwise_copy.source != NULL) {
        tidy_check_expr(d->variant.bitwise_copy.source, FALSE);
      }
      break;
    case dik_lambda: {
      a_lambda_ptr l = d->variant.constant.lambda;
      for (a_lambda_capture_ptr c = l ? l->capture_list : NULL; c != NULL; c = c->next) {
        if (c->is_init_capture) tidy_check_dynamic_init(c->captured.initializer);
      }
      tidy_check_constant(d->variant.constant.ptr);
      break;
    }
    case dik_constant:
    case dik_nonconstant_aggregate:
      tidy_check_constant(d->variant.constant.ptr);
      break;
    default:
      break;
  }
}

/* ---- Wave 6 ---- */

static a_boolean tidy_is_rangefor(const char *entity) {
  return entity != NULL && strcmp(entity, "rangefor") == 0;
}

static std::string tidy_list_entity(const char *entity) {
  return entity != NULL && strncmp(entity, "list;", 5) == 0 ? entity : "";
}

/* What was written in a macro's argument is reported there, as clang does (in
   `in_arg`); the macro's own text stays at the invocation. */
static a_source_position *tidy_in_argument(a_source_position *pos, a_source_position *in_arg) {
  if (pos == NULL ||
      !(pos->orig_seq > pos->seq || (pos->orig_seq == pos->seq && pos->orig_column > pos->column))) return pos;
  a_line_number from = 0, to = 0;
  *in_arg = *pos;
  in_arg->seq = pos->orig_seq;
  in_arg->column = pos->orig_column;
  if (tidy_in_primary(pos, &from) && tidy_in_primary(in_arg, &to) &&
      in_macro_arguments((uint32_t)from, (uint32_t)pos->column, (uint32_t)to, (uint32_t)in_arg->column)) {
    return in_arg;
  }
  return pos;
}

static void tidy_report(a_source_position *pos, const char *check, const char *msg,
                        const char *entity) {
  if (g_in_instance > 0 && !tidy_reports_in_instance(check)) return;
  a_line_number line = 0;
  /* clang-tidy does not report implicit-bool-conversion in a macro at all;
     left at the macro's name, tier2_checks.cc drops it. */
  a_source_position in_arg;
  if (strcmp(check, "readability-implicit-bool-conversion") != 0) pos = tidy_in_argument(pos, &in_arg);
  if (tidy_in_primary(pos, &line)) {
    /* An operand can be reached twice; say it once. */
    const uint32_t col = g_columns.byte_col((uint32_t)line, (uint32_t)pos->column);
    /* The findings by line, so as not to compare with every one: the line is
       never changed once pushed. */
    for (; g_indexed_diags < g_diag_count; ++g_indexed_diags) {
      g_diags_by_line[g_diags[g_indexed_diags].line].push_back(g_indexed_diags);
    }
    for (const size_t i : g_diags_by_line[(uint32_t)line]) {
      /* Not the findings of the headers' passes, which come first. */
      if (g_diags[i].header < 0 && g_diags[i].line == (uint32_t)line && g_diags[i].col == col &&
          strcmp(g_diags[i].check, check) == 0 && (g_in_instance > 0 || strcmp(g_diags[i].message, msg) == 0) &&
          /* A construction found by its argument moves back from it later. */
          tidy_list_entity(g_diags[i].entity_name) == tidy_list_entity(entity) &&
          /* A range-based for's own calls move to its `:` later: not the same. */
          tidy_is_rangefor(g_diags[i].entity_name) == tidy_is_rangefor(entity)) return;
    }
    push_sem_diag(EDG_SEM_PLAIN, check, (uint32_t)line, (uint32_t)pos->column, msg, entity);
  }
}

/* The operand as written: behind the conversions the front end added. */
static an_expr_node_ptr tidy_as_written(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_operation &&
         (e->variant.operation.kind == eok_cast || e->variant.operation.kind == eok_parens) &&
         e->variant.operation.operands != NULL) {
    an_expr_node_ptr in = e->variant.operation.operands;
    if (e->variant.operation.kind == eok_cast && e->expr_range.start.seq != 0 &&
        (e->expr_range.start.seq != in->expr_range.start.seq ||
         e->expr_range.start.column != in->expr_range.start.column)) {
      break; /* a cast the source spells out */
    }
    e = in;
  }
  return e;
}

/* The multiplication `e` is, also one folded to a constant, when its type is an integer narrower than `bytes`. */
static a_boolean tidy_narrow_multiplication(an_expr_node_ptr e, a_targ_size_t bytes) {
  for (int guard = 0; e != NULL && guard < 8; ++guard) {
    if (e->kind == enk_constant) {
      e = e->variant.constant.ptr != NULL ? e->variant.constant.ptr->expr : NULL;
    } else if (e->kind == enk_operation && e->variant.operation.kind == eok_parens) {
      e = e->variant.operation.operands;
    } else {
      break;
    }
  }
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_multiply || e->type == NULL) return FALSE;
  a_type_ptr t = skip_typerefs(e->type);
  return t->kind == tk_integer && t->size < bytes;
}

/* Whether both factors of the multiplication `e` are literal constants. */
static a_boolean tidy_constant_product(an_expr_node_ptr e) {
  while (e != NULL && ((e->kind == enk_constant && e->variant.constant.ptr != NULL && e->variant.constant.ptr->expr != NULL) ||
                       (e->kind == enk_operation && e->variant.operation.kind == eok_parens))) {
    e = e->kind == enk_constant ? e->variant.constant.ptr->expr : e->variant.operation.operands;
  }
  if (e == NULL) return FALSE;
  if (e->kind == enk_constant) return TRUE;
  if (e->kind != enk_operation || e->variant.operation.kind != eok_multiply) return FALSE;
  an_expr_node_ptr l = e->variant.operation.operands;
  return l != NULL && l->next != NULL && l->kind == enk_constant && l->next->kind == enk_constant;
}

static a_boolean tidy_is_std_exception(a_type_ptr t) {
  if (t == NULL) return FALSE;
  t = skip_typerefs(t);
  if (t->kind != tk_class && t->kind != tk_struct) return FALSE;
  const char *name = tidy_name(&t->source_corresp);
  if (name != NULL && strcmp(name, "exception") == 0) return TRUE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (tidy_is_std_exception(bc->type)) return TRUE;
  }
  return FALSE;
}

static a_boolean tidy_is_signed_char(a_type_ptr t) {
  if (t == NULL) return FALSE;
  t = skip_typerefs(t);
  return t->kind == tk_integer && !t->variant.integer.bool_type &&
         (t->variant.integer.int_kind == ik_signed_char ||
          (t->variant.integer.int_kind == ik_char && int_kind_is_signed[(int)ik_char]));
}

/* bugprone-signed-char-misuse: `e` is being stored into a wider integer. */
static std::string tidy_quoted_type(a_type_ptr t);

static void tidy_check_signed_char_store(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_cast) return;
  an_expr_node_ptr in = e->variant.operation.operands;
  a_type_ptr dst = e->type ? skip_typerefs(e->type) : NULL;
  if (in == NULL || in->kind == enk_constant || dst == NULL || dst->kind != tk_integer ||
      dst->variant.integer.bool_type || dst->size <= 1 || !tidy_is_signed_char(in->type) ||
      tidy_as_written(e) == e) {
    return;
  }
  for (const std::string &name : tidy_option_items("bugprone-signed-char-misuse", "CharTypedefsToIgnore", "")) {
    const char *n = in->type->kind == tk_typeref ? tidy_name(&in->type->source_corresp) : NULL;
    if (n != NULL && name == n) return;
  }
  const std::string msg = "'signed char' to " + tidy_quoted_type(e->type) +
                          " conversion; consider casting to 'unsigned char' first.";
  tidy_report(&in->expr_range.start, "bugprone-signed-char-misuse", msg.c_str());
}

/* modernize-use-nullptr's token pass knows a member only by its name: a `0`
   that the types say is a number takes its finding back ("<withdraw>" is
   kWithdraw of tier2_checks.h). */
static void tidy_withdraw_number_zero(an_expr_node_ptr expr) {
  for (an_expr_node_ptr o = expr->variant.operation.operands; o != NULL; o = o->next) {
    a_type_ptr t = o->type != NULL ? skip_typerefs(o->type) : NULL;
    if (t == NULL || (t->kind != tk_integer && t->kind != tk_float)) continue;
    an_expr_node_ptr c = tidy_as_written(o);
    a_line_number line = 0;
    if (c != NULL && c->kind == enk_constant && tidy_in_primary(&c->expr_range.start, &line)) {
      push_sem_diag(EDG_SEM_PLAIN, "modernize-use-nullptr", (uint32_t)line, (uint32_t)c->expr_range.start.column,
                    "<withdraw>", NULL);
    }
  }
}

/* Whether `t` or a base of it declares both `size()` or `length()` and a
   `bool empty() const`: what clang-tidy calls a container. */
static a_boolean tidy_container_class(a_type_ptr t, int depth) {
  t = t != NULL ? skip_typerefs(t) : NULL;
  if (t == NULL || !tidy_is_class(t) || depth > 16) return FALSE;
  a_class_type_supplement_ptr cs = class_type_supp(t);
  if (cs == NULL) return FALSE;
  a_boolean sized = FALSE, empty = FALSE;
  for (a_routine_ptr r = cs->assoc_scope != NULL ? cs->assoc_scope->routines : NULL; r != NULL; r = r->next) {
    const char *n = tidy_name(&r->source_corresp);
    a_type_ptr ft = r->type != NULL ? skip_typerefs(r->type) : NULL;
    if (n == NULL || ft == NULL || ft->kind != tk_routine || ft->variant.routine.extra_info->param_type_list != NULL) {
      continue;
    }
    if (strcmp(n, "size") == 0 || strcmp(n, "length") == 0) sized = TRUE;
    if (strcmp(n, "empty") == 0) empty = TRUE;
  }
  if (sized && empty) return TRUE;
  for (a_base_class_ptr b = cs->base_classes; b != NULL; b = b->next) {
    if (tidy_container_class(b->type, depth + 1)) return TRUE;
  }
  return FALSE;
}

/* readability-container-size-empty: the token pass does not know whether the
   object's class has an `empty` to call. */
static void tidy_withdraw_size_empty(an_expr_node_ptr expr) {
  an_expr_node_ptr f = expr->variant.operation.operands;
  if (f == NULL || f->kind != enk_routine || f->variant.routine.ptr == NULL) return;
  a_routine_ptr r = f->variant.routine.ptr;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL || (strcmp(n, "size") != 0 && strcmp(n, "length") != 0) || !r->source_corresp.is_class_member ||
      f->next == NULL || f->next->type == NULL) {
    return;
  }
  a_type_ptr t = skip_typerefs(f->next->type);
  if (t->kind == tk_pointer) t = skip_typerefs(t->variant.pointer.type);
  a_line_number line = 0;
  if (!tidy_is_class(t) || tidy_container_class(t, 0) || !tidy_in_primary(&expr->expr_range.start, &line)) return;
  push_sem_diag(EDG_SEM_PLAIN, "readability-container-size-empty", (uint32_t)line,
                (uint32_t)expr->expr_range.start.column, "<withdraw>", NULL);
}

static a_boolean tidy_in_namespace_std(const a_source_correspondence *sc);

/* modernize-min-max-use-initializer-list: an initializer list copies its
   elements, so some types are left alone; only the types say which. */
static void tidy_withdraw_min_max(an_expr_node_ptr expr) {
  an_expr_node_ptr f = expr->variant.operation.operands;
  if (f == NULL || f->kind != enk_routine || f->variant.routine.ptr == NULL) return;
  a_routine_ptr r = f->variant.routine.ptr;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL || (strcmp(n, "max") != 0 && strcmp(n, "min") != 0) || !tidy_in_namespace_std(&r->source_corresp) ||
      f->next == NULL || f->next->type == NULL) {
    return;
  }
  a_type_ptr t = skip_typerefs(f->next->type);
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) t = skip_typerefs(t->variant.pointer.type);
  const a_boolean left = tidy_trivially_copyable(t)
      ? (long long)t->size > edg_tidy_option_int("modernize-min-max-use-initializer-list",
                                                 "IgnoreTrivialTypesOfSizeAbove", 32)
      : edg_tidy_option_bool("modernize-min-max-use-initializer-list", "IgnoreNonTrivialTypes", TRUE);
  a_line_number line = 0;
  if (!left || !tidy_in_primary(&expr->expr_range.start, &line)) return;
  push_sem_diag(EDG_SEM_PLAIN, "modernize-min-max-use-initializer-list", (uint32_t)line,
                (uint32_t)expr->expr_range.start.column, "<withdraw>", NULL);
}

static void tidy_check_wave6_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL) return;
  a_type_ptr first = ops->type ? skip_typerefs(ops->type) : NULL;

  if (op == eok_assign && ops->next != NULL) tidy_check_signed_char_store(ops->next);
  if ((op == eok_assign || op == eok_eq || op == eok_ne) && ops->next != NULL) tidy_withdraw_number_zero(expr);
  if (op == eok_dot_member_call || op == eok_points_to_member_call) tidy_withdraw_size_empty(expr);
  if (op == eok_call) tidy_withdraw_min_max(expr);
  if ((op == eok_eq || op == eok_ne) && ops->next != NULL &&
      edg_tidy_option_bool("bugprone-signed-char-misuse", "DiagnoseSignedUnsignedCharComparisons", TRUE)) {
    an_expr_node_ptr l = tidy_as_written(ops), r = tidy_as_written(ops->next);
    a_type_ptr lt = l && l->type ? skip_typerefs(l->type) : NULL;
    a_type_ptr rt = r && r->type ? skip_typerefs(r->type) : NULL;
    if (lt && rt && lt->kind == tk_integer && rt->kind == tk_integer &&
        ((tidy_is_signed_char(lt) && rt->variant.integer.int_kind == ik_unsigned_char) ||
         (tidy_is_signed_char(rt) && lt->variant.integer.int_kind == ik_unsigned_char))) {
      tidy_report(&expr->expr_range.start, "bugprone-signed-char-misuse",
                  "comparison between 'signed char' and 'unsigned char'");
    }
  }

  if ((op == eok_dot_field || op == eok_points_to_field) && ops->next != NULL &&
      ops->next->kind == enk_field && ops->next->position.seq != 0) {
    /* clang spells a member of an anonymous union as two accesses, the second
       on an object of union type however the first was written. A named union
       counts only through `.`: through `->` the object is a pointer. */
    a_type_ptr cls = skip_typerefs(parent_class_of(ops->next->variant.field.ptr));
    a_boolean through_union = op == eok_dot_field && cls->kind == tk_union;
    while (cls->source_corresp.is_class_member &&
           (class_type_supp(cls)->anonymous_union_kind == auk_field ||
            cls->variant.class_struct_union.is_nonstd_anonymous_union_type)) {
      if (cls->kind == tk_union) through_union = TRUE;
      cls = skip_typerefs(parent_class_of(cls));
    }
    /* Nor through a typedef's name, which clang's matcher stops at. The object
       of an anonymous union's member has none. */
    const a_boolean direct = cls == skip_typerefs(parent_class_of(ops->next->variant.field.ptr));
    for (a_type_ptr t = ops->type; direct && through_union && t != NULL && t->kind == tk_typeref;
         t = t->variant.typeref.type) {
      if (t->source_corresp.name != NULL) through_union = FALSE;
    }
    if (through_union) {
      tidy_report(&ops->next->expr_range.start, "cppcoreguidelines-pro-type-union-access",
                  "do not access members of unions; consider using (boost::)variant instead");
    }
  }

  const a_boolean on_pointer = first != NULL && first->kind == tk_pointer &&
                               !first->variant.pointer.is_reference;
  /* `p + a * b`, `p[a * b]`: the offset is widened to ptrdiff_t. */
  if ((op == eok_padd || op == eok_psubtract || op == eok_subscript || op == eok_padd_assign ||
       op == eok_psubtract_assign) && ops != NULL && ops->next != NULL) {
    an_expr_node_ptr index = ops->next;
    if (index->type != NULL && skip_typerefs(index->type)->kind == tk_pointer) index = ops;
    if (tidy_narrow_multiplication(tidy_as_written(index), targ_sizeof_pointer)) {
      tidy_report(&expr->expr_range.start, "bugprone-implicit-widening-of-multiplication-result",
                  "result of multiplication is used as a pointer offset after an implicit widening conversion to "
                  "type 'ptrdiff_t'");
    }
  }
  const char *arith = "do not use pointer arithmetic";
  if (op == eok_padd || op == eok_psubtract || op == eok_padd_assign ||
      op == eok_psubtract_assign) {
    tidy_report(&expr->position, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
  } else if (on_pointer && (op == eok_pre_incr || op == eok_post_incr ||
                            op == eok_pre_decr || op == eok_post_decr) &&
             !edg_tidy_option_bool("cppcoreguidelines-pro-bounds-pointer-arithmetic",
                                   "AllowIncrementDecrementOperators", FALSE)) {
    tidy_report(&expr->position, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
  } else if (op == eok_subscript) {
    an_expr_node_ptr base = tidy_as_written(ops);
    const a_boolean of_array = base != NULL && base->kind == enk_operation &&
                               base->variant.operation.kind == eok_array_to_pointer;
    if (of_array) {
      an_expr_node_ptr index = tidy_as_written(ops->next);
      /* A variable length array has no bound to check an index against. */
      an_expr_node_ptr decayed = base->variant.operation.operands;
      a_type_ptr at = decayed != NULL && decayed->type != NULL ? skip_typerefs(decayed->type) : NULL;
      const a_boolean vla = at != NULL && at->kind == tk_array && at->variant.array.is_vla;
      /* A reference to an array is not an array to the check. */
      const a_boolean through_reference =
          decayed != NULL && decayed->kind == enk_operation && decayed->variant.operation.kind == eok_ref_indirect;
      /* The check passes over implicit code, which a lambda's body is in. */
      const a_boolean in_lambda = g_curr_routine != NULL && g_curr_routine->source_corresp.is_class_member &&
                                  tidy_is_lambda_class((a_type_ptr)parent_class_of(g_curr_routine));
      if (index != NULL && index->kind != enk_constant && !vla && !in_lambda && !through_reference) {
        tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-bounds-constant-array-index",
                    "do not use array subscript when the index is not an integer constant expression");
      }
    } else {
      tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
    }
  }

  /* `obj.static_member`, data or function.  In a template the member may be
     anything yet. */
  if ((op == eok_dot_static || op == eok_points_to_static) && ops != NULL && ops->next != NULL &&
      (ops->next->kind == enk_variable ||
       (ops->next->kind == enk_constant && ops->next->variant.constant.ptr != NULL &&
        ops->next->variant.constant.ptr->kind != ck_template_param) ||
       (ops->next->kind == enk_routine && ops->next->variant.routine.ptr != NULL)) &&
      ops->type != NULL && skip_typerefs(ops->type)->kind != tk_template_param) {
    /* At the object; a call's expression starts at the member name. */
    /* The indirection through a reference has no position of its own, and
       `this->m` written `m` has it on the member. */
    an_expr_node_ptr object = ops;
    while (object->expr_range.start.seq == 0 && object->kind == enk_operation &&
           object->variant.operation.operands != NULL) {
      an_expr_node_ptr inner = object->variant.operation.operands;
      object = inner->next != NULL && inner->next->expr_range.start.seq != 0 ? inner->next : inner;
    }
    /* The fix writes the object's class for the object: `Class::|member`. */
    std::string hint;
    a_type_ptr held = skip_typerefs(ops->type);
    if (op == eok_points_to_static && held->kind == tk_pointer) held = skip_typerefs(held->variant.pointer.type);
    const char *member = ops->next->kind == enk_variable
                             ? tidy_name(&ops->next->variant.variable.ptr->source_corresp)
                             : ops->next->kind == enk_routine ? tidy_name(&ops->next->variant.routine.ptr->source_corresp) : NULL;
    if (ops->next->kind == enk_constant) {
      /* A folded member constant keeps the variable it was read from. */
      an_expr_node_ptr from = ops->next->variant.constant.ptr->expr;
      if (from != NULL && from->kind == enk_variable) member = tidy_name(&from->variant.variable.ptr->source_corresp);
    }
    if ((held->kind == tk_class || held->kind == tk_struct || held->kind == tk_union) && member != NULL &&
        !held->variant.class_struct_union.is_template_class && tidy_name(&held->source_corresp) != NULL &&
        !tidy_in_std(&held->source_corresp)) {
      const std::string name = tidy_qualified_name(&held->source_corresp).substr(2);
      /* clang-tidy edits only a short qualifier. */
      size_t parts = 1;
      for (size_t at = name.find("::"); at != std::string::npos; at = name.find("::", at + 2)) ++parts;
      if (parts <= 3) hint = name + "::|" + member;
    } else if ((held->kind == tk_class || held->kind == tk_struct) && member != NULL &&
               tidy_name(&held->source_corresp) != NULL && tidy_in_std(&held->source_corresp)) {
      /* The strings of `char` go by their aliases. */
      const std::string name = tidy_name(&held->source_corresp);
      a_class_type_supplement_ptr supp = class_type_supp(held);
      a_template_arg_ptr arg = supp != NULL ? supp->template_arg_list : NULL;
      if ((name == "basic_string" || name == "basic_string_view") && arg != NULL && arg->kind == tak_type) {
        a_type_ptr of = skip_typerefs(arg->variant.type);
        if (of->kind == tk_integer && !of->variant.integer.enum_type && !of->variant.integer.wchar_t_type &&
            of->variant.integer.int_kind == ik_char) {
          hint = std::string(name == "basic_string" ? "std::string" : "std::string_view") + "::|" + member;
        }
      }
    }
    tidy_report(object->expr_range.start.seq != 0 ? &object->expr_range.start : &expr->expr_range.start,
                "readability-static-accessed-through-instance",
                "static member accessed through instance", hint.c_str());
  }

  if (op == eok_derived_class_cast && ops != NULL && ops->type != NULL && expr->type != NULL) {
    /* tier2_checks.cc keeps this only where the source says static_cast. */
    a_type_ptr source = skip_typerefs(ops->type);
    if (source->kind == tk_pointer) source = skip_typerefs(source->variant.pointer.type);
    const a_boolean polymorphic = is_class_struct_union_type(source) &&
        source->variant.class_struct_union.any_virtual_functions_including_in_base_classes;
    if (polymorphic) {
      tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-type-static-cast-downcast",
                  "do not use static_cast to downcast from a base to a derived class; use dynamic_cast instead",
                  "virtual");
    } else if (edg_tidy_option_bool("cppcoreguidelines-pro-type-static-cast-downcast", "StrictMode", TRUE)) {
      tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-type-static-cast-downcast",
                  "do not use static_cast to downcast from a base to a derived class");
    }
  }
}

/* bugprone-parent-virtual-call: `Grand::f()` skipping an override in a base.
   tier2_checks.cc keeps it only where the call is written qualified. */
static void tidy_check_parent_call(an_expr_node_ptr expr, a_routine_ptr callee, a_type_ptr owner) {
  if (callee == NULL || owner == NULL || !callee->is_virtual ||
      !callee->source_corresp.is_class_member) return;
  a_type_ptr target = parent_class_of(callee);
  const char *fname = tidy_name(&callee->source_corresp);
  a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(owner));
  if (supp == NULL || fname == NULL || target == skip_typerefs(owner)) return;
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    a_type_ptr mid = skip_typerefs(bc->type);
    if (!bc->direct || mid == target || !is_derived_from(mid, target)) continue;
    a_class_type_supplement_ptr ms = class_type_supp(mid);
    for (an_il_entity_list_entry_ptr e = ms ? ms->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      const char *rn = r ? tidy_name(&r->source_corresp) : NULL;
      if (rn != NULL && strcmp(rn, fname) == 0) {
        const char *tn = tidy_name(&target->source_corresp);
        std::string mn = tidy_name(&mid->source_corresp) ? tidy_name(&mid->source_corresp) : "?";
        for (a_scope_ptr p = mid->source_corresp.parent_scope;
             p != NULL && p->kind == sck_namespace && p->variant.assoc_namespace != NULL;
             p = p->variant.assoc_namespace->source_corresp.parent_scope) {
          const char *ns = tidy_name(&p->variant.assoc_namespace->source_corresp);
          if (ns != NULL) mn = std::string(ns) + "::" + mn;
        }
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "qualified name '%s::%s' refers to a member overridden in subclass; did you mean '%s'?",
                 tn ? tn : "?", fname, mn.c_str());
        tidy_report(&expr->expr_range.start, "bugprone-parent-virtual-call", msg, fname);
        return;
      }
    }
  }
}

static a_boolean tidy_class_has_move_ctor(a_type_ptr type) {
  a_class_type_supplement_ptr supp = class_type_supp(type);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->special_kind != sfk_constructor || r->is_deleted) continue;
    a_type_ptr ft = skip_typerefs(r->type);
    a_param_type_ptr p = ft->variant.routine.extra_info->param_type_list;
    a_type_ptr pt = p ? skip_typerefs(p->type) : NULL;
    if (pt && pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference &&
        skip_typerefs(pt->variant.pointer.type) == type) {
      return TRUE;
    }
  }
  return FALSE;
}

/* No copy operation or destructor of its own, so it moves implicitly. */
static a_boolean tidy_moves_implicitly(a_type_ptr type) {
  a_class_type_supplement_ptr supp = class_type_supp(type);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->compiler_generated) continue;
    if (r->special_kind == sfk_destructor ||
        (r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign)) return FALSE;
    if (r->special_kind != sfk_constructor) continue;
    a_param_type_ptr p = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    a_type_ptr pt = p ? skip_typerefs(p->type) : NULL;
    if (pt && pt->kind == tk_pointer && pt->variant.pointer.is_reference &&
        skip_typerefs(pt->variant.pointer.type) == type) return FALSE;
  }
  return TRUE;
}

/* Fields assigned somewhere in a constructor body. */
static void tidy_assigned_fields(an_expr_node_ptr e, std::unordered_set<const void *> &out) {
  if (e == NULL) return;
  if (e->kind == enk_object_lifetime) {
    tidy_assigned_fields(e->variant.object_lifetime.expr, out);
    return;
  }
  if (e->kind != enk_operation) return;
  an_expr_node_ptr ops = e->variant.operation.operands;
  if (e->variant.operation.kind == eok_assign && ops != NULL && ops->kind == enk_operation &&
      (ops->variant.operation.kind == eok_dot_field ||
       ops->variant.operation.kind == eok_points_to_field)) {
    an_expr_node_ptr f = ops->variant.operation.operands->next;
    if (f != NULL && f->kind == enk_field) out.insert(f->variant.field.ptr);
  }
  for (an_expr_node_ptr o = ops; o != NULL; o = o->next) tidy_assigned_fields(o, out);
}

static void tidy_assigned_in(a_statement_ptr s, std::unordered_set<const void *> &out) {
  for (; s != NULL; s = s->next) {
    if (s->kind == stmk_expr) tidy_assigned_fields(s->expr, out);
    else if (s->kind == stmk_block) tidy_assigned_in(s->variant.block.statements, out);
  }
}

/* The checks on a constructor's member initializers. Positions of the
   initializers themselves are found in the source by tier2_checks.cc, from the
   constructor's position and the field name. */
/* `void swap(T&)` of `T`, or a free `swap(T&, T&)`. */
static a_boolean tidy_is_swap(a_routine_ptr r, a_type_ptr owner) {
  a_type_ptr t = skip_typerefs(r->type);
  a_param_type_ptr p = t->variant.routine.extra_info->param_type_list;
  const a_boolean member = r->source_corresp.is_class_member;
  if (p == NULL) return FALSE;
  a_type_ptr a = skip_typerefs(p->type);
  if (a->kind != tk_pointer || !a->variant.pointer.is_reference || a->variant.pointer.is_rvalue_reference) return FALSE;
  a_type_ptr obj = skip_typerefs(a->variant.pointer.type);
  if (member) return p->next == NULL && owner != NULL && obj == skip_typerefs(owner);
  if (p->next == NULL || p->next->next != NULL) return FALSE;
  a_type_ptr b = skip_typerefs(p->next->type);
  return b->kind == tk_pointer && b->variant.pointer.is_reference && skip_typerefs(b->variant.pointer.type) == obj;
}

/* Whether two initializers of a scalar are the same value written out. */
static a_boolean tidy_same_value(a_dynamic_init_ptr a, a_dynamic_init_ptr b) {
  auto value = [](a_dynamic_init_ptr d) -> a_constant_ptr {
    return d->kind == dik_constant ? d->variant.constant.ptr : NULL;
  };
  auto zero = [&](a_dynamic_init_ptr d) {
    a_constant_ptr c = value(d);
    return d->kind == dik_zero || (c != NULL && c->kind == ck_integer && cmplit_integer_constant(c, 0) == 0);
  };
  if (zero(a) || zero(b)) return zero(a) && zero(b);
  return value(a) != NULL && value(b) != NULL && compare_constants(value(a), value(b), 0);
}

static a_boolean tidy_trivially_constructed(a_type_ptr t) {
  a_symbol_ptr sym = symbol_for(t);
  if (sym != NULL && (sym->kind == sk_class_or_struct_tag || sym->kind == sk_union_tag)) {
    a_class_symbol_supplement_ptr cssp = class_symbol_supp(sym);
    if (cssp != NULL) return has_trivial_default_constructor(cssp);
  }
  /* A C header's struct can be left with another symbol: a class that
     declares no constructor and has no virtual function. */
  a_class_type_supplement_ptr supp = t->variant.class_struct_union.extra_info;
  a_scope_ptr scope = supp != NULL ? supp->assoc_scope : NULL;
  for (a_routine_ptr r = scope != NULL ? scope->routines : NULL; r != NULL; r = r->next) {
    if (r->is_virtual || (r->special_kind == sfk_constructor && !r->compiler_generated)) return FALSE;
  }
  return supp == NULL || !supp->is_lambda_closure_class;
}

/* Whether a default-initialized object of type `t` is left with an
   indeterminate value: a number, a pointer, or a class with a trivial default
   constructor that holds one. */
static a_boolean tidy_needs_init(a_type_ptr t, int depth = 0) {
  t = skip_typerefs(t);
  if (t->kind == tk_integer || t->kind == tk_float) return TRUE;
  if (t->kind == tk_pointer) return !t->variant.pointer.is_reference;
  if ((t->kind != tk_class && t->kind != tk_struct) || depth > 8 || !tidy_trivially_constructed(t)) return FALSE;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    while (ft->kind == tk_array) ft = skip_typerefs(ft->variant.array.element_type);
    if (!f->has_initializer && tidy_needs_init(ft, depth + 1)) return TRUE;
  }
  a_class_type_supplement_ptr supp = t->variant.class_struct_union.extra_info;
  for (a_base_class_ptr bc = supp != NULL ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (bc->direct && tidy_needs_init(bc->type, depth + 1)) return TRUE;
  }
  return FALSE;
}

static void tidy_check_wave6_ctor(a_routine_ptr rout, a_type_ptr owner, a_scope_ptr fscope,
                                  uint32_t line, uint32_t col) {
  if (owner == NULL || rout->special_kind != sfk_constructor) return;
  a_type_ptr cls = skip_typerefs(owner);
  if (cls->kind == tk_union) return;
  a_param_type_ptr first =
      skip_typerefs(rout->type)->variant.routine.extra_info->param_type_list;
  a_type_ptr pt = first ? skip_typerefs(first->type) : NULL;
  const a_boolean is_move = pt && pt->kind == tk_pointer &&
                            pt->variant.pointer.is_rvalue_reference &&
                            skip_typerefs(pt->variant.pointer.type) == cls;

  std::unordered_set<const void *> initialized;
  a_boolean delegating = FALSE;
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    if (ci->kind == cik_delegation) delegating = TRUE;
    if ((ci->kind == cik_direct_base_class || ci->kind == cik_virtual_base_class) && is_move &&
        !ci->compiler_generated && ci->initializer != NULL && ci->initializer->kind == dik_constructor) {
      a_type_ptr base = skip_typerefs(ci->variant.base_class->type);
      a_routine_ptr used = ci->initializer->variant.constructor.ptr;
      a_type_ptr ut = used ? skip_typerefs(used->type) : NULL;
      a_param_type_ptr up = ut ? ut->variant.routine.extra_info->param_type_list : NULL;
      a_type_ptr upt = up ? skip_typerefs(up->type) : NULL;
      const char *bname = tidy_name(&base->source_corresp);
      if (bname != NULL && upt != NULL && upt->kind == tk_pointer && upt->variant.pointer.is_reference &&
          !upt->variant.pointer.is_rvalue_reference && skip_typerefs(upt->variant.pointer.type) == base &&
          tidy_class_has_move_ctor(base)) {
        push_sem_diag(EDG_SEM_PLAIN, "performance-move-constructor-init", line, col,
                      "move constructor initializes base class by calling a copy constructor", bname);
      }
    }
    if ((ci->kind == cik_direct_base_class) && !ci->compiler_generated && ci->initializer != NULL &&
        ci->initializer->kind == dik_constructor && ci->initializer->variant.constructor.args == NULL) {
      /* A copy constructor may name the base to avoid a compiler's warning. */
      const a_boolean copying = pt && pt->kind == tk_pointer && pt->variant.pointer.is_reference &&
                                !pt->variant.pointer.is_rvalue_reference &&
                                skip_typerefs(pt->variant.pointer.type) == cls;
      a_type_ptr base = skip_typerefs(ci->variant.base_class->type);
      const char *bname = tidy_name(&base->source_corresp);
      if (bname != NULL && !(copying && edg_tidy_option_bool("readability-redundant-member-init",
                                                              "IgnoreBaseInCopyConstructors", FALSE))) {
        char msg[256];
        snprintf(msg, sizeof(msg), "initializer for base class '%s' is redundant", bname);
        push_sem_diag(EDG_SEM_PLAIN, "readability-redundant-member-init", line, col, msg, bname);
      }
    }
    if (ci->kind != cik_field) continue;
    a_field_ptr f = ci->variant.field;
    if (ci->compiler_generated || ci->use_field_initializer) continue;
    initialized.insert(f);
    a_dynamic_init_ptr di = ci->initializer;
    const char *fname = tidy_name(&f->source_corresp);
    if (di == NULL || fname == NULL) continue;
    a_type_ptr ft = skip_typerefs(f->type);
    const a_boolean is_class = ft->kind == tk_class || ft->kind == tk_struct;
    if (di->kind == dik_constructor && is_class) {
      a_routine_ptr used = di->variant.constructor.ptr;
      a_type_ptr ut = used ? skip_typerefs(used->type) : NULL;
      a_param_type_ptr up = ut ? ut->variant.routine.extra_info->param_type_list : NULL;
      a_type_ptr upt = up ? skip_typerefs(up->type) : NULL;
      const a_boolean copies = upt && upt->kind == tk_pointer &&
                               upt->variant.pointer.is_reference &&
                               !upt->variant.pointer.is_rvalue_reference &&
                               skip_typerefs(upt->variant.pointer.type) == ft;
      if (is_move && copies && tidy_class_has_move_ctor(ft)) {
        push_sem_diag(EDG_SEM_PLAIN, "performance-move-constructor-init", line, col,
                      "move constructor initializes class member by calling a copy constructor", fname);
      }
      if (di->variant.constructor.args == NULL) {
        char msg[256];
        snprintf(msg, sizeof(msg), "initializer for member '%s' is redundant", fname);
        push_sem_diag(EDG_SEM_PLAIN, "readability-redundant-member-init", line, col, msg, fname);
      }
    }
    /* Given again what the field says itself. */
    if (f->has_initializer && f->initializer != NULL && !is_class && tidy_same_value(di, f->initializer)) {
      char msg[256];
      snprintf(msg, sizeof(msg), "member initializer for '%s' is redundant", fname);
      push_sem_diag(EDG_SEM_PLAIN, "modernize-use-default-member-init", line, col, msg, fname);
    }
    if (first == NULL && !f->has_initializer &&
        (di->kind == dik_constant || di->kind == dik_zero) && !is_class) {
      char msg[256];
      snprintf(msg, sizeof(msg), "use default member initializer for '%s'", fname);
      tidy_report(&f->source_corresp.decl_position, "modernize-use-default-member-init", msg, fname);
    }
  }

  if (delegating || rout->is_defaulted || rout->compiler_generated) return;
  if (fscope->assoc_block != NULL) tidy_assigned_in(fscope->assoc_block, initialized);
  std::string missing, zeros;
  for (a_field_ptr f = cls->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    if (!edg_tidy_option_bool("cppcoreguidelines-pro-type-member-init", "IgnoreArrays", FALSE)) {
      while (ft->kind == tk_array) ft = skip_typerefs(ft->variant.array.element_type);
    }
    const char *fname = tidy_name(&f->source_corresp);
    if (!tidy_needs_init(ft) || fname == NULL || f->has_initializer || initialized.count(f)) continue;
    if (!missing.empty()) missing += ", ";
    missing += fname;
    zeros += tidy_zero_literal(f->type) + ";";
  }
  if (!missing.empty()) {
    const std::string msg = "constructor does not initialize these fields: " + missing;
    push_sem_diag(EDG_SEM_PLAIN, "cppcoreguidelines-pro-type-member-init", line, col, msg.c_str(), zeros.c_str());
  }
  a_class_type_supplement_ptr supp = cls->variant.class_struct_union.extra_info;
  for (a_base_class_ptr bc = supp != NULL ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!bc->direct || !tidy_needs_init(bc->type)) continue;
    a_boolean given = FALSE;
    for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
      given |= (ci->kind == cik_direct_base_class || ci->kind == cik_virtual_base_class) && !ci->compiler_generated &&
               ci->variant.base_class == bc;
    }
    const char *bname = tidy_name(&bc->type->source_corresp);
    if (given || bname == NULL) continue;
    const std::string msg = std::string("constructor does not initialize these bases: ") + bname;
    push_sem_diag(EDG_SEM_PLAIN, "cppcoreguidelines-pro-type-member-init", line, col, msg.c_str(), NULL);
  }
}

/* ---- Wave 7 ---- */

/* Whether `w` names an object, whose value a read of takes. */
static a_boolean tidy_reads_object(an_expr_node_ptr w) {
  if (w->kind == enk_variable || w->is_lvalue) return TRUE;
  if (w->kind != enk_operation) return FALSE;
  switch (w->variant.operation.kind) {
    case eok_dot_field:
    case eok_points_to_field:
    case eok_subscript:
    case eok_indirect:
    case eok_ref_indirect:
      return TRUE;
    default:
      return FALSE;
  }
}

static void tidy_check_wave7_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL) return;
  if ((op == eok_lt || op == eok_gt || op == eok_le || op == eok_ge || op == eok_eq || op == eok_ne) &&
      ops->next != NULL) {
    /* std::cmp_less and the rest are C++20; Qt has them for C++17. */
    const a_boolean qt = il_header.std_version < 202002;
    if (qt && (il_header.std_version < 201703 ||
               !edg_tidy_option_bool("modernize-use-integer-sign-comparison", "EnableQtSupport", FALSE))) {
      return;
    }
    int sides = 0;
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
      an_expr_node_ptr w = tidy_as_written(o);
      /* A written cast the comparison does not convert again counts as what it
         casts, when that is read from an object: clang-tidy wants the implicit
         cast under it. */
      if (w != NULL && w->kind == enk_operation && w->variant.operation.kind == eok_cast && !w->compiler_generated &&
          w->variant.operation.operands != NULL && w->type != NULL && o->type != NULL &&
          skip_typerefs(w->type) == skip_typerefs(o->type)) {
        an_expr_node_ptr under = tidy_as_written(w->variant.operation.operands);
        if (under != NULL && under->type != NULL &&
            (tidy_reads_object(under) || skip_typerefs(under->type) != skip_typerefs(w->type))) {
          w = under;
        }
      }
      a_type_ptr t = w && w->type ? skip_typerefs(w->type) : NULL;
      a_type_ptr to = o->type ? skip_typerefs(o->type) : NULL;
      if (t == NULL || to == NULL || t->kind != tk_integer || to->kind != tk_integer || t->variant.integer.bool_type ||
          t->variant.integer.enum_type || w->kind == enk_constant ||
          t->variant.integer.int_kind == ik_char) return;
      /* clang-tidy asks each side to be an implicit cast: a value read from an
         object, or one converted for the comparison.  `n - o >= big` and a
         call's result compared as they are do not count. */
      if (t->variant.integer.int_kind == to->variant.integer.int_kind && !tidy_reads_object(w)) return;
      sides |= int_kind_is_signed[(int)t->variant.integer.int_kind] ? 1 : 2;
    }
    if (sides == 3) {
      tidy_report(&expr->expr_range.start, "modernize-use-integer-sign-comparison",
                  "comparison between 'signed' and 'unsigned' integers", qt ? "q20" : NULL);
    }
  }
}

static const char *tidy_access_name(an_access_specifier a) {
  return a == as_public ? "public" : a == as_protected ? "protected" : "private";
}

/* The member function of `cls` or its bases with this name and these parameters. */
static a_routine_ptr tidy_find_base_method(a_type_ptr cls, a_routine_ptr like, a_type_ptr *found) {
  a_class_type_supplement_ptr supp = class_type_supp(cls);
  const char *name = tidy_name(&like->source_corresp);
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!bc->direct) continue;
    a_type_ptr base = skip_typerefs(bc->type);
    a_class_type_supplement_ptr bs = class_type_supp(base);
    for (an_il_entity_list_entry_ptr e = bs ? bs->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      const char *rn = r ? tidy_name(&r->source_corresp) : NULL;
      if (rn == NULL || strcmp(rn, name) != 0 || r->special_kind != sfk_none) continue;
      a_param_type_ptr a = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
      a_param_type_ptr b = skip_typerefs(like->type)->variant.routine.extra_info->param_type_list;
      while (a && b && skip_typerefs(a->type) == skip_typerefs(b->type)) { a = a->next; b = b->next; }
      if (a == NULL && b == NULL) { *found = base; return r; }
    }
    if (a_routine_ptr r = tidy_find_base_method(base, like, found)) return r;
  }
  return NULL;
}

/* A member function's storage class is also sc_static when it has internal
   linkage (anonymous namespace), so staticness is the lack of `this`. */
static a_boolean tidy_is_static_member(a_routine_ptr r) {
  a_type_ptr t = skip_typerefs(r->type);
  return t->kind == tk_routine && t->variant.routine.extra_info->this_class == NULL;
}

static a_boolean tidy_is_interface(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->variant.class_struct_union.field_list != NULL) return FALSE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r && !r->compiler_generated && r->special_kind == sfk_none && !r->pure_virtual &&
        !tidy_is_static_member(r)) return FALSE;
  }
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!tidy_is_interface(bc->type)) return FALSE;
  }
  return TRUE;
}

static std::vector<std::string> tidy_option_items(const char *check, const char *name, const char *def);
static std::string tidy_qualified_name(const a_source_correspondence *s);

/* The routine of a base class that `like`, a destructor or an operator, overrides. */
static a_routine_ptr tidy_find_base_special(a_type_ptr cls, a_routine_ptr like, a_type_ptr *found) {
  a_class_type_supplement_ptr supp = class_type_supp(cls);
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!bc->direct) continue;
    a_type_ptr base = skip_typerefs(bc->type);
    a_class_type_supplement_ptr bs = class_type_supp(base);
    for (an_il_entity_list_entry_ptr e = bs ? bs->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      if (r == NULL || r->special_kind != like->special_kind || !r->is_virtual) continue;
      a_type_ptr a = skip_typerefs(r->type), b = skip_typerefs(like->type);
      if (like->special_kind == sfk_operator && r->variant.opname_kind != like->variant.opname_kind) continue;
      if (like->special_kind == sfk_conversion &&
          skip_typerefs(a->variant.routine.return_type) != skip_typerefs(b->variant.routine.return_type)) continue;
      a_param_type_ptr p = a->variant.routine.extra_info->param_type_list;
      a_param_type_ptr q = b->variant.routine.extra_info->param_type_list;
      while (p && q && skip_typerefs(p->type) == skip_typerefs(q->type)) { p = p->next; q = q->next; }
      if (p == NULL && q == NULL) { *found = base; return r; }
    }
    if (a_routine_ptr r = tidy_find_base_special(base, like, found)) return r;
  }
  return NULL;
}

/* misc-override-with-different-visibility, with its options. */
static void tidy_check_visibility(a_routine_ptr r, a_routine_ptr over, a_type_ptr base, const std::string &name) {
  static const char *const check = "misc-override-with-different-visibility";
  const an_access_specifier from = (an_access_specifier)over->source_corresp.access;
  const an_access_specifier to = (an_access_specifier)r->source_corresp.access;
  if (from == to) return;
  const char *which = edg_tidy_option(check, "DisallowedVisibilityChange");
  if (which != NULL && strcmp(which, "widening") == 0 && !(to < from)) return;
  if (which != NULL && strcmp(which, "narrowing") == 0 && !(to > from)) return;
  const std::string qualified = tidy_qualified_name(&over->source_corresp);
  const std::string plain = qualified.substr(qualified.rfind(':') + 1);
  for (const std::string &p : tidy_option_items(check, "IgnoredFunctions", "")) {
    const std::string &subject = p.rfind("::", 0) == 0 ? qualified
                                 : p.find(':') != std::string::npos ? qualified.substr(2) : plain;
    if (edg_tidy_regex_found(p.c_str(), subject.c_str())) return;
  }
  const char *bn = tidy_name(&base->source_corresp);
  char msg[512];
  snprintf(msg, sizeof(msg), "visibility of function '%s' is changed from %s in class '%s' to %s", name.c_str(),
           tidy_access_name(from), bn ? bn : "?", tidy_access_name(to));
  tidy_report(&r->source_corresp.decl_position, check, msg);
}

static void tidy_check_wave7_class(a_type_ptr type) {
  if (type->kind == tk_union) return;
  a_class_type_supplement_ptr supp = class_type_supp(type);
  const char *cname = tidy_name(&type->source_corresp);
  if (supp == NULL || cname == NULL) return;
  int bases = 0, concrete = 0;
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    if (!bc->direct) continue;
    ++bases;
    if (!tidy_is_interface(bc->type)) ++concrete;
  }
  if (concrete > 1) {
    tidy_report(&type->source_corresp.decl_position, "misc-multiple-inheritance",
                "inheriting multiple classes that aren't pure virtual is discouraged");
  }
  if (bases == 0) return;
  const bool destructors = edg_tidy_option_bool("misc-override-with-different-visibility", "CheckDestructors", FALSE);
  const bool operators = edg_tidy_option_bool("misc-override-with-different-visibility", "CheckOperators", FALSE);
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; (destructors || operators) && e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->compiler_generated || !r->is_virtual) continue;
    const bool destructor = r->special_kind == sfk_destructor;
    if (destructor ? !destructors
                   : !operators || (r->special_kind != sfk_operator && r->special_kind != sfk_conversion)) continue;
    a_type_ptr base = NULL;
    a_routine_ptr over = tidy_find_base_special(type, r, &base);
    if (over == NULL) continue;
    const char *n = tidy_name(&r->source_corresp);
    std::string name = n != NULL ? n : "";
    if (destructor) name = std::string("~") + cname;
    tidy_check_visibility(r, over, base, name);
  }
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->compiler_generated || r->special_kind != sfk_none ||
        tidy_is_static_member(r)) continue;
    const char *rn = tidy_name(&r->source_corresp);
    a_type_ptr base = NULL;
    a_routine_ptr over = rn ? tidy_find_base_method(type, r, &base) : NULL;
    if (over == NULL) continue;
    const char *bn = tidy_name(&base->source_corresp);
    char msg[512];
    bool hidden = false;
    for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
      hidden = hidden || (bc->direct && skip_typerefs(bc->type) == base && bc->derivation != NULL &&
                          bc->derivation->access != as_public);
    }
    const bool same_qualifiers =
        skip_typerefs(r->type)->variant.routine.extra_info->qualifiers ==
        skip_typerefs(over->type)->variant.routine.extra_info->qualifiers;
    if (!r->is_virtual && !over->is_virtual) {
      if (hidden || !same_qualifiers) continue;
      snprintf(msg, sizeof(msg), "'%s::%s' shadows method with the same name in class '%s'", cname, rn,
               bn ? bn : "?");
      tidy_report(&r->source_corresp.decl_position, "bugprone-derived-method-shadowing-base-method", msg);
    } else if (r->is_virtual) {
      tidy_check_visibility(r, over, base, rn);
    }
  }
}

static void tidy_check_length(a_source_correspondence *sc, const char *what) {
  const char *name = tidy_name(sc);
  if (name == NULL || name[0] == '\0') return;
  /* The options' names, and clang-tidy's defaults for them. */
  const char *kind = "Variable", *ignore = "";
  int min = 3;
  if (strcmp(what, "parameter") == 0) {
    kind = "Parameter", ignore = "^[n]$";
  } else if (strcmp(what, "loop variable") == 0) {
    kind = "LoopCounter", ignore = "^[ijk_]$", min = 2;
  } else if (strcmp(what, "exception variable") == 0) {
    kind = "Exception", ignore = "^[e]$", min = 2;
  }
  char option[64];
  snprintf(option, sizeof(option), "Minimum%sNameLength", kind);
  min = (int)edg_tidy_option_int("readability-identifier-length", option, min);
  const int length = (int)strlen(name);
  if (length >= min) return;
  snprintf(option, sizeof(option), "Ignored%s%sNames", kind,
           strcmp(kind, "Exception") == 0 ? "Variable" : "");
  const char *set = edg_tidy_option("readability-identifier-length", option);
  if (set != NULL) ignore = set;
  if (ignore[0] != '\0' && edg_tidy_regex_found(ignore, name)) return;
  char msg[160];
  snprintf(msg, sizeof(msg), "%s name '%s' is too short, expected at least %d characters",
           strcmp(what, "loop variable") == 0 ? "variable" : what, name, min);
  tidy_report(&sc->decl_position, "readability-identifier-length", msg, name);
}

/* An object built by name and dropped at once: `Lock(m);`. */
static void tidy_check_unused_raii(a_statement_ptr s) {
  /* A temporary that ends the block lives as long as a named one would. */
  if (s->next == NULL || s->compiler_generated || (s->next->kind == stmk_return && s->next->compiler_generated)) return;
  an_expr_node_ptr e = s->expr;
  if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e == NULL || e->kind != enk_temp_init || e->variant.init.dynamic_init == NULL) return;
  /* Only a construction written here: not a call's result, nor a cast. */
  const a_dynamic_init_kind made = e->variant.init.dynamic_init->kind;
  if (made != dik_constructor && made != dik_zero) return;
  a_type_ptr t = e->type ? skip_typerefs(e->type) : NULL;
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct)) return;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (an_il_entity_list_entry_ptr m = supp ? supp->member_declarations : NULL; m != NULL; m = m->next) {
    if (m->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)m->entity.ptr;
    if (r && r->special_kind == sfk_destructor && !r->compiler_generated && !r->is_defaulted) {
      tidy_report(&e->expr_range.start, "bugprone-unused-raii",
                  "object destroyed immediately after creation; did you mean to name the object?");
      return;
    }
  }
}

/* ---- Wave 8 ---- */

/* A scoped enum keeps its enumerators in a scope; the two are a union. */
static a_constant_ptr tidy_enum_constants(a_type_ptr t) {
  if (!t->variant.integer.is_scoped_enum) return t->variant.integer.enum_info.constant_list;
  a_scope_ptr s = t->variant.integer.enum_info.assoc_scope;
  return s != NULL ? s->constants : NULL;
}

static a_boolean tidy_enum_has_zero(a_type_ptr t) {
  for (a_constant_ptr c = tidy_enum_constants(t); c != NULL; c = c->next) {
    if (c->kind != ck_integer) return TRUE;
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(&c->variant.integer_value,
                                             int_kind_is_signed[(int)c->type->variant.integer.int_kind], &v, &err);
    if (!err && v == 0) return TRUE;
  }
  return FALSE;
}

/* bugprone-non-zero-enum-to-bool-conversion and undefined memory manipulation. */
static void tidy_check_wave8_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL) return;
  if (op == eok_bool_cast || (op == eok_cast && expr->type != NULL &&
                              skip_typerefs(expr->type)->kind == tk_integer &&
                              skip_typerefs(expr->type)->variant.integer.bool_type)) {
    an_expr_node_ptr in = tidy_as_written(ops);
    a_type_ptr t = in && in->type ? skip_typerefs(in->type) : NULL;
    if (t != NULL && t->kind == tk_integer && t->variant.integer.enum_type && !tidy_enum_has_zero(t) &&
        !tidy_type_allowed("bugprone-non-zero-enum-to-bool-conversion", t, "EnumIgnoreList")) {
      const char *tn = tidy_name(&t->source_corresp);
      char msg[256];
      snprintf(msg, sizeof(msg),
               "conversion of '%s' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator",
               tn ? tn : "?");
      tidy_report(&ops->expr_range.start, "bugprone-non-zero-enum-to-bool-conversion", msg);
    }
  }
  if (op != eok_call || ops->kind != enk_routine) return;
  const char *fn = tidy_name(&ops->variant.routine.ptr->source_corresp);
  if (fn == NULL) return;
  const a_boolean copies = strcmp(fn, "memcpy") == 0 || strcmp(fn, "memmove") == 0;
  if (!copies && strcmp(fn, "memset") != 0) return;
  int index = 0;
  for (an_expr_node_ptr a = ops->next; a != NULL && index < (copies ? 2 : 1); a = a->next, ++index) {
    an_expr_node_ptr w = tidy_as_written(a);
    a_type_ptr pt = w && w->type ? skip_typerefs(w->type) : NULL;
    if (pt == NULL || pt->kind != tk_pointer) continue;
    a_type_ptr obj = skip_typerefs(pt->variant.pointer.type);
    if ((obj->kind != tk_class && obj->kind != tk_struct) || tidy_trivially_copyable(obj)) continue;
    const char *tn = tidy_name(&obj->source_corresp);
    const a_boolean is_const =
        (f_get_type_qualifiers(pt->variant.pointer.type, TRUE) & TQ_CONST) != 0;
    char msg[256];
    snprintf(msg, sizeof(msg), "undefined behavior, %s object type '%s%s' is not TriviallyCopyable",
             index == 0 ? "destination" : "source", is_const ? "const " : "", tn ? tn : "?");
    tidy_report(&expr->expr_range.start, "bugprone-undefined-memory-manipulation", msg);
  }
}

/* Whether evaluating `e` calls something that may throw, or a throwing `new`. */
/* Nothing declared, or declared potentially throwing: `noexcept(false)`, `throw(X)`. */
static a_boolean tidy_declares_throwing(an_exception_specification_ptr es) {
  if (es == NULL) return TRUE;
  if (es->compiler_generated || es->indeterminate) return FALSE;
  if (!es->is_noexcept) return es->variant.exception_specification_type_list != NULL;
  a_constant_ptr c = es->variant.noexcept_arg;
  if (c == NULL || c->kind != ck_integer) return FALSE;
  a_host_large_integer v = 0;
  a_boolean err = FALSE;
  conv_integer_value_to_host_large_integer(&c->variant.integer_value, FALSE, &v, &err);
  return !err && v == 0;
}

static a_boolean tidy_initializer_may_throw(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 16) return FALSE;
  if (e->kind == enk_object_lifetime) return tidy_initializer_may_throw(e->variant.object_lifetime.expr, depth + 1);
  if (e->kind == enk_new_delete) return !e->variant.new_delete->placement_new;
  if (e->kind == enk_routine) return FALSE;
  if (e->kind != enk_operation) return FALSE;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (e->variant.operation.kind == eok_call && o != NULL && o->kind == enk_routine) {
    a_routine_ptr r = o->variant.routine.ptr;
    a_type_ptr ft = r != NULL ? skip_typerefs(r->type) : NULL;
    if (ft != NULL && !r->compiler_generated && !r->is_declared_constexpr &&
        tidy_declares_throwing(ft->variant.routine.extra_info->exception_specification)) {
      return TRUE;
    }
  }
  for (; o != NULL; o = o->next) {
    if (tidy_initializer_may_throw(o, depth + 1)) return TRUE;
  }
  return FALSE;
}

/* A constructor that lacks `noexcept`; a defaulted one computes its own. */
static a_boolean tidy_default_may_throw(a_type_ptr t, int depth);

static a_boolean tidy_ctor_may_throw(a_routine_ptr ctor) {
  if (ctor == NULL || ctor->is_declared_constexpr) return FALSE;
  if (!tidy_declares_throwing(skip_typerefs(ctor->type)->variant.routine.extra_info->exception_specification)) return FALSE;
  /* `T() = default;` throws as what it constructs does. */
  if (ctor->is_defaulted && !ctor->compiler_generated && ctor->source_corresp.is_class_member &&
      skip_typerefs(ctor->type)->variant.routine.extra_info->param_type_list == NULL) {
    return tidy_default_may_throw((a_type_ptr)parent_class_of(ctor), 0);
  }
  return !ctor->compiler_generated && !ctor->is_defaulted;
}

/* Whether default-initializing a base or a member of `t` may throw. */
static a_boolean tidy_default_may_throw(a_type_ptr t, int depth) {
  t = skip_typerefs(t);
  if (depth > 8 || (t->kind != tk_class && t->kind != tk_struct)) return FALSE;
  std::vector<a_type_ptr> parts;
  if (a_class_type_supplement_ptr supp = class_type_supp(t)) {
    for (a_base_class_ptr b = supp->base_classes; b != NULL; b = b->next) {
      if (b->direct) parts.push_back(b->type);
    }
  }
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (!f->has_initializer) parts.push_back(f->type);
  }
  for (a_type_ptr part : parts) {
    part = skip_typerefs(part);
    while (part->kind == tk_array) part = skip_typerefs(part->variant.array.element_type);
    if (part->kind != tk_class && part->kind != tk_struct) continue;
    a_class_type_supplement_ptr supp = class_type_supp(part);
    a_boolean written = FALSE;
    for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine || e->entity.ptr == NULL) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      if (r->special_kind != sfk_constructor || r->compiler_generated ||
          skip_typerefs(r->type)->variant.routine.extra_info->param_type_list != NULL) continue;
      written = TRUE;
      if (!r->is_declared_constexpr && !r->is_defaulted &&
          tidy_declares_throwing(skip_typerefs(r->type)->variant.routine.extra_info->exception_specification)) return TRUE;
      if (r->is_defaulted && tidy_default_may_throw(part, depth + 1)) return TRUE;
    }
    if (!written && tidy_default_may_throw(part, depth + 1)) return TRUE;
  }
  return FALSE;
}

/* The members and elements of an aggregate initializer. */
static a_boolean tidy_aggregate_may_throw(a_constant_ptr c, int depth) {
  if (c == NULL || depth > 24) return FALSE;
  if (c->kind == ck_dynamic_init) {
    a_dynamic_init_ptr d = c->variant.dynamic_init.ptr;
    if (d == NULL) return FALSE;
    if (d->kind == dik_constructor) return tidy_ctor_may_throw(d->variant.constructor.ptr);
    if (d->kind == dik_expression) return tidy_initializer_may_throw(d->variant.expression, 0);
    return d->kind == dik_nonconstant_aggregate && tidy_aggregate_may_throw(d->variant.constant.ptr, depth + 1);
  }
  if (c->kind != ck_aggregate) return FALSE;
  for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) {
    if (tidy_aggregate_may_throw(e, depth + 1)) return TRUE;
  }
  return FALSE;
}

static void tidy_report_static_throw(a_variable_ptr v) {
  if (tidy_type_allowed("bugprone-throwing-static-initialization", v->type)) return;
  const char *name = tidy_name(&v->source_corresp);
  char msg[256];
  snprintf(msg, sizeof(msg),
           "initialization of '%s' with %s storage duration may throw an exception that cannot be caught",
           name ? name : "?", v->is_thread_local ? "thread_local" : "static");
  a_source_position start = v->source_corresp.decl_position;
  tidy_report(&start, "bugprone-throwing-static-initialization", msg);
}

/* Whether building `d` runs a constructor that is not constexpr, or leaves an object with a destructor:
   clang's initializer is then not a constant one. */
static a_boolean tidy_static_needs_ctor(a_dynamic_init_ptr d, int depth);
static a_boolean tidy_aggregate_needs_ctor(a_constant_ptr c, int depth) {
  if (c == NULL || depth > 24) return FALSE;
  if (c->kind == ck_dynamic_init) return tidy_static_needs_ctor(c->variant.dynamic_init.ptr, depth + 1);
  if (c->kind != ck_aggregate) return FALSE;
  for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) {
    if (tidy_aggregate_needs_ctor(e, depth + 1)) return TRUE;
  }
  return FALSE;
}
static a_boolean tidy_static_needs_ctor(a_dynamic_init_ptr d, int depth) {
  if (d == NULL || depth > 24) return FALSE;
  if (d->kind == dik_constructor) {
    a_routine_ptr ctor = d->variant.constructor.ptr;
    return ctor != NULL && (!ctor->is_declared_constexpr || d->destructor != NULL);
  }
  return d->kind == dik_nonconstant_aggregate && tidy_aggregate_needs_ctor(d->variant.constant.ptr, depth + 1);
}

/* `P p;` with a trivial default constructor, which is not constexpr once there is a member to leave unset. */
static a_boolean tidy_default_initialized_members(a_variable_ptr v) {
  if (v->has_explicit_initializer || (v->init_kind != initk_none && v->init_kind != initk_zero)) return FALSE;
  a_type_ptr t = skip_typerefs(v->type);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (t->kind != tk_class && t->kind != tk_struct) return FALSE;
  for (int guard = 0; guard < 8; ++guard) {
    if (t->variant.class_struct_union.field_list != NULL) return TRUE;
    a_class_type_supplement_ptr ct = t->variant.class_struct_union.extra_info;
    if (ct == NULL || ct->base_classes == NULL) break;
    t = skip_typerefs(ct->base_classes->type);
  }
  return FALSE;
}

/* A namespace-scope object built by a constructor at run time. */
static void tidy_check_static_object(a_variable_ptr v) {
  if (v->compiler_generated || v->storage_class == sc_extern || v->is_constexpr) return;
  a_boolean thrown = FALSE;
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL &&
      v->initializer.dynamic->kind == dik_expression &&
      tidy_initializer_may_throw(v->initializer.dynamic->variant.expression, 0)) {
    tidy_report_static_throw(v);
    return;
  }
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL &&
      v->initializer.dynamic->kind == dik_nonconstant_aggregate &&
      tidy_aggregate_may_throw(v->initializer.dynamic->variant.constant.ptr, 0)) {
    tidy_report_static_throw(v);
    thrown = TRUE;
  }
  a_source_position start = v->source_corresp.decl_position;
  a_boolean built = tidy_default_initialized_members(v);
  a_routine_ptr ctor = NULL;
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL) {
    built = tidy_static_needs_ctor(v->initializer.dynamic, 0);
    if (v->initializer.dynamic->kind == dik_constructor) ctor = v->initializer.dynamic->variant.constructor.ptr;
  }
  /* `std::shared_ptr<T> p;`: the constexpr constructor was folded, the destructor stays. */
  built |= v->init_kind == initk_dynamic && v->initializer.dynamic != NULL && !v->has_explicit_initializer &&
           v->initializer.dynamic->kind == dik_constant && v->initializer.dynamic->destructor != NULL;
  if (!built) return;
  /* tier2_checks.cc moves this one to the start of the declaration. */
  tidy_report(&start, "fuchsia-statically-constructed-objects",
              "static objects are disallowed; if possible, use a constexpr constructor instead");
  if (!thrown && ctor != NULL && !ctor->is_declared_constexpr && tidy_ctor_may_throw(ctor)) tidy_report_static_throw(v);
}

/* Semantic hooks of the ext/ files: each registers what it looks at. */
struct SemExtension {
  void (*expr)(an_expr_node_ptr) = NULL;
  void (*statement)(a_statement_ptr) = NULL;
  void (*routine)(a_routine_ptr, a_type_ptr owner) = NULL;
  void (*type)(a_type_ptr) = NULL;
  void (*scope)(a_scope_ptr) = NULL;
  void (*ctor)(a_dynamic_init_ptr) = NULL; /* every constructor call of an initialization */
};
static std::vector<SemExtension> &sem_extensions() {
  static std::vector<SemExtension> v;
  return v;
}
struct RegisterSem {
  explicit RegisterSem(const SemExtension &e) { sem_extensions().push_back(e); }
};

static void tidy_ctor_hooks(a_dynamic_init_ptr d) {
  for (const SemExtension &e : sem_extensions()) {
    if (e.ctor != NULL) e.ctor(d);
  }
}

/* `::outer::inner::name`, as the options' regexes are written. */
static std::string tidy_qualified_name(const a_source_correspondence *s) {
  const char *n = tidy_name(const_cast<a_source_correspondence *>(s));
  std::string name = std::string("::") + (n != NULL ? n : "");
  a_scope_ptr p = s->parent_scope;
  for (; p != NULL && p->kind == sck_class_struct_union; p = p->variant.assoc_type->source_corresp.parent_scope) {
    const char *c = tidy_name(&p->variant.assoc_type->source_corresp);
    if (c != NULL) name = std::string("::") + c + name;
  }
  for (; p != NULL && p->kind == sck_namespace;) {
    a_namespace_ptr ns = p->variant.assoc_namespace;
    if (ns == NULL) break;
    const char *c = tidy_name(&ns->source_corresp);
    if (c != NULL && !ns->is_inline) name = std::string("::") + c + name;
    p = ns->source_corresp.parent_scope;
  }
  return name;
}

static const char *tidy_int_kind_name(an_integer_kind k);

/* Whether AllowedTypes of `check` names `t`: an entry with a ':' is matched
   against the qualified name. */
static a_boolean tidy_type_allowed(const char *check, a_type_ptr t, const char *option) {
  if (t == NULL) return FALSE;
  const std::vector<std::string> patterns = tidy_option_items(check, option, "");
  if (patterns.empty()) return FALSE;
  a_type_ptr u = t->kind == tk_typeref && t->source_corresp.name != NULL ? t : skip_typerefs(t);
  std::string plain, qualified;
  if (u->source_corresp.name != NULL) {
    plain = tidy_name(&u->source_corresp);
    qualified = tidy_qualified_name(&u->source_corresp);
  } else if (u->kind == tk_integer) {
    plain = qualified = tidy_int_kind_name(u->variant.integer.int_kind);
  }
  for (const std::string &p : patterns) {
    if (edg_tidy_regex_found(p.c_str(), (p.find(':') == std::string::npos ? plain : qualified).c_str())) return TRUE;
  }
  return FALSE;
}


#include "ext/bugprone.inc"
#include "ext/modern.inc"
#include "ext/core.inc"
static void tidy_check_lambda_swappable(a_type_ptr closure, a_boolean invoker);
#include "ext/libs.inc"
#include "ext/tokfix.inc"
#include "ext/remaining.inc"
#include "ext/flow.inc"
#include "ext/audit1.inc"
#include "ext/expr.inc"

/* Whether the floating constant is a whole number `dst` holds. */
static a_boolean tidy_fits_integer(a_constant_ptr c, a_type_ptr src, a_type_ptr dst) {
  a_boolean pos = FALSE, neg = FALSE, nan = FALSE;
  const a_number_buffer text =
      fp_to_string(src->variant.float_kind, &c->variant.float_value, &pos, &neg, &nan);
  if (pos || neg || nan) return FALSE;
  const long double v = strtold(text.as_temp_characters(), NULL);
  long double limit = 1;
  for (unsigned i = 0; i < 8 * (unsigned)dst->size && i < 128; ++i) limit *= 2;
  const a_boolean is_signed = int_kind_is_signed[(int)dst->variant.integer.int_kind];
  if (is_signed) limit /= 2;
  return v < limit && v >= (is_signed ? -limit : 0) && v == __builtin_truncl(v);
}

/* The `*` of `*X`, where X is a function pointer, or NULL. */
static an_expr_node_ptr tidy_function_deref_operand(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == eok_parens) {
    e = e->variant.operation.operands;
  }
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_indirect) return NULL;
  an_expr_node_ptr o = e->variant.operation.operands;
  a_type_ptr t = o ? skip_typerefs(o->type) : NULL;
  return t != NULL && t->kind == tk_pointer && skip_typerefs(t->variant.pointer.type)->kind == tk_routine ? o : NULL;
}

/* readability-redundant-function-ptr-dereference: `*` of what a function
   decayed to, as in `**fp` or `*name`; `(*fp)()` is fine. */
static void tidy_check_function_deref(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->variant.operation.kind != eok_indirect) return;
  an_expr_node_ptr o = tidy_function_deref_operand(e);
  while (o != NULL && o->kind == enk_operation && o->variant.operation.kind == eok_parens) {
    o = o->variant.operation.operands;
  }
  if (o == NULL) return;
  a_boolean decayed = tidy_function_deref_operand(o) != NULL || o->kind == enk_routine ||
                      (o->kind == enk_operation && o->variant.operation.operands != NULL &&
                       (o->variant.operation.kind == eok_address_of && o->compiler_generated));
  if (o->kind == enk_operation && o->variant.operation.kind == eok_ref_indirect) {
    /* A reference to a function. */
    an_expr_node_ptr r = o->variant.operation.operands;
    a_type_ptr t = r ? skip_typerefs(r->type) : NULL;
    decayed = t != NULL && t->kind == tk_pointer && skip_typerefs(t->variant.pointer.type)->kind == tk_routine;
  }
  if (decayed) {
    tidy_report(&e->position, "readability-redundant-function-ptr-dereference",
                "redundant repeated dereference of function pointer");
  }
}

/* Conversions a compound assignment already reports. */
static std::unordered_set<an_expr_node_ptr> tidy_narrowing_skip;

/* The bits an integer type has for a value, and a floating type for a mantissa. */
static int tidy_value_bits(a_type_ptr t) {
  if (t->kind == tk_integer) {
    return (int)t->size * 8 - (int_kind_is_signed[(int)t->variant.integer.int_kind] ? 1 : 0);
  }
  if (t->size <= 2) return 11;
  if (t->size == 4) return 24;
  return t->size == 8 ? 53 : 64;
}

/* A bit-field narrower than int promotes to int, whatever its declared type. */
static a_boolean tidy_small_bit_field(an_expr_node_ptr e) {
  e = e != NULL ? tidy_as_written(e) : NULL;
  if (e == NULL || e->kind != enk_operation) return FALSE;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_dot_field && op != eok_points_to_field) return FALSE;
  an_expr_node_ptr m = e->variant.operation.operands;
  m = m != NULL ? m->next : NULL;
  a_field_ptr f = m != NULL && m->kind == enk_field ? m->variant.field.ptr : NULL;
  return f != NULL && f->is_bit_field && f->bit_size < targ_sizeof_int * 8;
}

/* Narrowing in a template instantiation is reported only when asked for. */
static a_boolean tidy_skips_instantiation(void) {
  return g_curr_routine != NULL && g_curr_routine->is_template_function && !g_curr_routine->is_specialized &&
         !g_curr_routine->is_prototype_instantiation &&
         !edg_tidy_option_bool("bugprone-narrowing-conversions", "WarnWithinTemplateInstantiation", FALSE);
}

/* bugprone-narrowing-conversions: `src` is implicitly converted to `dst`. */
static void tidy_report_narrowing(a_type_ptr dst, a_type_ptr src, a_type_ptr dst_written, a_type_ptr src_written,
                                  a_boolean constant, uint32_t line, uint32_t col) {
  if (tidy_skips_instantiation()) return;
  const a_boolean src_int = src->kind == tk_integer && !src->variant.integer.bool_type;
  const a_boolean dst_int = dst->kind == tk_integer && !dst->variant.integer.bool_type;
  a_boolean narrows = FALSE, to_signed = FALSE;
  if (dst_int && src_int) {
    /* An unsigned destination wraps, which is defined. */
    to_signed = TRUE;
    narrows = int_kind_is_signed[(int)dst->variant.integer.int_kind] &&
              !src->variant.integer.enum_type && tidy_value_bits(src) > tidy_value_bits(dst);
  } else if (dst_int) {
    narrows = src->kind == tk_float;
  } else if (dst->kind == tk_float) {
    narrows = (src->kind == tk_float && src->size > dst->size) ||
              (src_int && !src->variant.integer.enum_type && tidy_value_bits(src) > tidy_value_bits(dst));
  } else if (dst->kind == tk_integer && dst->variant.integer.bool_type) {
    narrows = src->kind == tk_float;
  }
  if (!narrows) return;
  const char *check = "bugprone-narrowing-conversions";
  if (dst_int && src_int && !edg_tidy_option_bool(check, "WarnOnIntegerNarrowingConversion", TRUE)) return;
  if (src_int && src->size == dst->size && !edg_tidy_option_bool(check, "WarnOnEquivalentBitWidth", TRUE)) return;
  if (dst->kind == tk_float && src_int &&
      !edg_tidy_option_bool(check, "WarnOnIntegerToFloatingPointNarrowingConversion", TRUE)) {
    return;
  }
  if (dst->kind == tk_float && src->kind == tk_float &&
      !edg_tidy_option_bool(check, "WarnOnFloatingPointNarrowingConversion", TRUE)) {
    return;
  }
  for (const std::string &t : tidy_option_items(check, "IgnoreConversionFromTypes", "")) {
    if (tidy_type_str(src_written, FALSE, NULL) == t) return;
  }
  std::string msg = std::string("narrowing conversion from ") + (constant ? "constant " : "") +
                    tidy_quoted_type(src_written) + " to ";
  if (to_signed) {
    msg += "signed type " + tidy_quoted_type(dst_written) + " is implementation-defined";
  } else {
    msg += tidy_quoted_type(dst_written);
  }
  push_sem_diag(EDG_SEM_NARROWING_CONVERSION, "bugprone-narrowing-conversions", line, col, msg.c_str(), NULL);
}

/* A floating constant that a whole number holds, given to an integer: only
   PedanticMode asks for the integer. */
static void tidy_report_pedantic_constant(a_type_ptr dst_written, a_type_ptr src_written, a_type_ptr dst,
                                          uint32_t line, uint32_t col) {
  if (dst->kind != tk_integer || dst->variant.integer.bool_type ||
      !edg_tidy_option_bool("bugprone-narrowing-conversions", "PedanticMode", FALSE)) {
    return;
  }
  if (tidy_skips_instantiation()) return;
  const std::string msg = "constant value should be of type of type " + tidy_quoted_type(dst_written) +
                          " instead of " + tidy_quoted_type(src_written);
  push_sem_diag(EDG_SEM_NARROWING_CONVERSION, "bugprone-narrowing-conversions", line, col, msg.c_str(), NULL);
}

/* `s += wide`: the right operand, as the usual promotions leave it, is what is
   narrowed to the left one. */
/* `member.reset(new T)`: the token pass only knows the pointers the file itself declares. */
static void tidy_check_reset_new(an_expr_node_ptr expr) {
  if (expr->kind != enk_operation || (expr->variant.operation.kind != eok_dot_member_call &&
                                      expr->variant.operation.kind != eok_points_to_member_call)) return;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL || ops->kind != enk_routine || ops->next == NULL || ops->next->next == NULL) return;
  a_routine_ptr r = ops->variant.routine.ptr;
  if (r == NULL || !r->source_corresp.is_class_member || !tidy_in_std(&parent_class_of(r)->source_corresp)) return;
  const char *fn = tidy_name(&r->source_corresp);
  const char *cls = tidy_name(&parent_class_of(r)->source_corresp);
  if (fn == NULL || cls == NULL || strcmp(fn, "reset") != 0) return;
  const a_boolean unique = strcmp(cls, "unique_ptr") == 0;
  if (!unique && strcmp(cls, "__shared_ptr") != 0 && strcmp(cls, "shared_ptr") != 0) return;
  an_expr_node_ptr arg = tidy_as_written(ops->next->next);
  if (arg == NULL || arg->kind != enk_new_delete) return;
  a_new_delete_supplement_ptr nd = arg->variant.new_delete;
  if (nd == NULL || !nd->is_new || nd->placement_new || nd->type == NULL) return;
  a_type_ptr made = skip_typerefs(nd->type);
  /* `unique_ptr<T[]>::reset` is not offered a factory. */
  a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(parent_class_of(r)));
  a_template_arg_ptr held = supp != NULL ? supp->template_arg_list : NULL;
  if (held != NULL && held->kind == tak_type && skip_typerefs(held->variant.type)->kind == tk_array) return;
  /* An array has no factory here, and `new int` leaves a value the factory would set. */
  if (made->kind == tk_array || (made->kind != tk_class && made->kind != tk_struct && !nd->has_new_initializer)) return;
  const char *check = unique ? "modernize-make-unique" : "modernize-make-shared";
  const char *named = edg_tidy_option(check, "MakeSmartPtrFunction");
  const std::string message = "use " + std::string(named != NULL && *named != '\0' ? named
                                                   : unique ? "std::make_unique" : "std::make_shared") + " instead";
  tidy_report(&expr->position, check, message.c_str(), "reset");
}

static void tidy_check_compound_narrowing(an_expr_node_ptr expr) {
  if (expr->kind != enk_operation) return;
  const an_expr_operator_kind op = expr->variant.operation.kind;
  if (op != eok_add_assign && op != eok_subtract_assign && op != eok_multiply_assign && op != eok_divide_assign &&
      op != eok_remainder_assign && op != eok_shiftl_assign && op != eok_shiftr_assign && op != eok_and_assign &&
      op != eok_or_assign && op != eok_xor_assign) {
    return;
  }
  an_expr_node_ptr lhs = expr->variant.operation.operands;
  if (lhs == NULL || lhs->next == NULL || lhs->type == NULL) return;
  an_expr_node_ptr rhs = tidy_as_written(lhs->next);
  if (rhs == NULL || rhs->type == NULL) return;
  for (an_expr_node_ptr e = lhs->next; e != NULL && e != rhs && e->kind == enk_operation;
       e = e->variant.operation.operands) {
    tidy_narrowing_skip.insert(e);
  }
  a_type_ptr dst = skip_typerefs(lhs->type), src = skip_typerefs(rhs->type), written = rhs->type;
  if (src->kind == tk_integer && src->size < 4) src = written = integer_type(ik_int);
  if (rhs->kind == enk_constant) {
    a_constant_ptr c = rhs->variant.constant.ptr;
    if (c == NULL || c->kind != ck_float || dst->kind == tk_float) return;
    if (tidy_fits_integer(c, src, dst)) {
      a_line_number at = 0;
      if (rhs->expr_range.start.seq != 0 && tidy_in_primary(&rhs->expr_range.start, &at)) {
        tidy_report_pedantic_constant(lhs->type, written, dst, (uint32_t)at, (uint32_t)rhs->expr_range.start.column);
      }
      return;
    }
  }
  a_line_number line = 0;
  if (rhs->expr_range.start.seq == 0 || !tidy_in_primary(&rhs->expr_range.start, &line)) return;
  tidy_report_narrowing(dst, src, lhs->type, written, rhs->kind == enk_constant, (uint32_t)line,
                        (uint32_t)rhs->expr_range.start.column);
}

static void tidy_check_expr(an_expr_node_ptr expr, a_boolean is_discarded_top) {
  if (expr == NULL) return;
  for (const SemExtension &e : sem_extensions()) {
    if (e.expr != NULL) e.expr(expr);
  }

  tidy_check_function_deref(expr);

  if (expr->kind == enk_throw && expr->variant.throw_info != NULL) {
    a_throw_supplement_ptr ts = expr->variant.throw_info;
    a_type_ptr t = ts->type ? skip_typerefs(ts->type) : NULL;
    a_dynamic_init_ptr di = ts->dynamic_init;
    a_source_position operand = expr->expr_range.start;
    operand.column += 6; /* past `throw ` */
    if (t != NULL && t->kind == tk_pointer && !t->variant.pointer.is_reference) {
      a_type_ptr to = skip_typerefs(t->variant.pointer.type);
      if (!(to->kind == tk_integer && to->size == 1)) {
        tidy_report(&operand, "misc-throw-by-value-catch-by-reference",
                    "throw expression throws a pointer; it should throw a non-pointer value instead");
      }
    }
    if (di != NULL && edg_tidy_option_bool("misc-throw-by-value-catch-by-reference", "CheckThrowTemporaries", TRUE)) {
      an_expr_node_ptr source = di->kind == dik_expression ? di->variant.expression
                                : di->kind == dik_constructor ? di->variant.constructor.args : NULL;
      a_variable_ptr v = source != NULL ? tidy_variable_of(source) : NULL;
      if (v != NULL && v->source_corresp.is_local_to_function && !v->is_parameter && !v->is_handler_param) {
        tidy_report(&operand, "misc-throw-by-value-catch-by-reference",
                    "throw expression should throw anonymous temporary values instead");
      }
    }
    if (t != NULL && !tidy_is_std_exception(t)) {
      const char *tn = (t->kind == tk_class || t->kind == tk_struct) ? tidy_name(&t->source_corresp)
                       : (t->kind == tk_integer && t->variant.integer.int_kind == ik_int) ? "int"
                       : (t->kind == tk_pointer) ? "a pointer" : "a fundamental type";
      char msg[256];
      snprintf(msg, sizeof(msg),
               "throwing an exception whose type '%s' is not derived from 'std::exception'",
               tn ? tn : "?");
      /* The column is that of the thrown operand, after `throw`. */
      a_source_position pos = expr->expr_range.start;
      pos.column += 6;
      tidy_report(&pos, "hicpp-exception-baseclass", msg);
    }
  }

  if (expr->kind == enk_variable) {
    if (expr->variant.variable.ptr != NULL && expr->variant.variable.ptr->is_this_parameter) {
      g_body_uses_this = TRUE;
    }
    return;
  }
  if (expr->kind == enk_temp_init || expr->kind == enk_lambda) {
    tidy_check_dynamic_init(expr->variant.init.dynamic_init);
    return;
  }
  /* A folded operand keeps what was written beside its value. */
  if (expr->kind == enk_constant && expr->variant.constant.ptr != NULL && expr->variant.constant.ptr->expr != NULL) {
    tidy_check_expr(expr->variant.constant.ptr->expr, is_discarded_top);
    return;
  }
  if (expr->kind == enk_new_delete) {
    a_new_delete_supplement_ptr nd = expr->variant.new_delete;
    if (nd == NULL) return;
    /* The arguments of an allocation are the implicit size and alignment. */
    for (an_expr_node_ptr a = nd->arg; a != NULL; a = a->next) {
      if (!nd->is_new || nd->placement_new) tidy_check_expr(a, FALSE);
    }
    tidy_check_dynamic_init(nd->dynamic_init);
    tidy_check_expr(nd->number_of_elements, FALSE);
    return;
  }
  if (expr->kind == enk_throw && expr->variant.throw_info != NULL) {
    tidy_check_dynamic_init(expr->variant.throw_info->dynamic_init);
    return;
  }
  if (expr->kind == enk_condition && expr->variant.condition != NULL) {
    /* `if (init; cond)`: EDG's traversal leaves the init-statement out. */
    tidy_check_stmt(expr->variant.condition->initialization);
    tidy_condition_decls(expr->variant.condition->initialization,
                         [](a_dynamic_init_ptr d) { tidy_check_dynamic_init(d); });
    tidy_check_dynamic_init(expr->variant.condition->dynamic_init);
    tidy_check_expr(expr->variant.condition->expr, FALSE);
    return;
  }
  if (expr->kind == enk_statement) {
    tidy_check_stmt(expr->variant.statement);
    return;
  }
  if (expr->kind == enk_object_lifetime) {
    tidy_check_expr(expr->variant.object_lifetime.expr, is_discarded_top);
    return;
  }

  a_line_number eline = 0;
  a_boolean in_prim = tidy_in_primary(&expr->expr_range.start, &eline);
  uint32_t ecol = (uint32_t)expr->expr_range.start.column;

  if (expr->kind == enk_operation) {
    an_expr_operator_kind op = expr->variant.operation.kind;
    an_expr_node_ptr ops = expr->variant.operation.operands;
    tidy_check_wave6_operation(expr);
    tidy_check_reset_new(expr);
    tidy_check_wave7_operation(expr);
    tidy_check_wave8_operation(expr);
    tidy_check_compound_narrowing(expr);
    /* `bool b = d;` converts through its own operator. */
    if (op == eok_bool_cast && expr->compiler_generated && ops != NULL && ops->type != NULL &&
        skip_typerefs(ops->type)->kind == tk_float) {
      a_line_number line = 0;
      if (ops->expr_range.start.seq != 0 && tidy_in_primary(&ops->expr_range.start, &line)) {
        tidy_report_narrowing(skip_typerefs(expr->type), skip_typerefs(ops->type), expr->type, ops->type,
                              ops->kind == enk_constant, (uint32_t)line, (uint32_t)ops->expr_range.start.column);
      }
    }

    /* Cast-based semantic checks:
       - bugprone-narrowing-conversions
       - bugprone-integer-division
       - bugprone-signed-char-misuse
       - bugprone-implicit-widening-of-multiplication-result
       - bugprone-bool-pointer-implicit-conversion */
    if (op == eok_cast && ops != NULL) {
      a_line_number nline = 0;
      uint32_t ncol = 0;
      a_boolean is_implicit = (expr->expr_range.start.seq == 0) ||
                              (expr->expr_range.start.seq == ops->expr_range.start.seq &&
                               expr->expr_range.start.column == ops->expr_range.start.column);
      a_boolean n_in_prim = in_prim;
      if (n_in_prim) {
        nline = eline;
        ncol = ecol;
      } else if (tidy_in_primary(&ops->expr_range.start, &nline)) {
        n_in_prim = TRUE;
        ncol = (uint32_t)ops->expr_range.start.column;
      }
      /* A written cast to a floating type does not bring the fraction back. */
      if (!is_implicit && op == eok_cast && expr->type != NULL && ops->type != NULL &&
          skip_typerefs(expr->type)->kind == tk_float && skip_typerefs(ops->type)->kind == tk_integer &&
          n_in_prim && tidy_int_division(ops, 0) != NULL) {
        tidy_report_int_division(tidy_int_division(ops, 0), nline, ncol);
      }
      if (is_implicit && n_in_prim) {
        a_type_ptr dst = skip_typerefs(expr->type);
        a_type_ptr src = skip_typerefs(ops->type);
        if (dst && src) {
          if (!tidy_narrowing_skip.count(expr) &&
              !(dst->kind == tk_integer && tidy_small_bit_field(ops) && dst->size >= targ_sizeof_int)) {
            const a_boolean constant = ops->kind == enk_constant && ops->variant.constant.ptr != NULL;
            if (constant && ops->variant.constant.ptr->kind == ck_float && dst->kind == tk_integer &&
                tidy_fits_integer(ops->variant.constant.ptr, src, dst)) {
              tidy_report_pedantic_constant(expr->type, ops->type, dst, (uint32_t)nline, ncol);
            }
            /* Constant integers are checked by value, which is not done here. */
            if (!constant || (ops->variant.constant.ptr->kind == ck_float && dst->kind != tk_float &&
                              !tidy_fits_integer(ops->variant.constant.ptr, src, dst))) {
              if (ops->kind == enk_operation && ops->variant.operation.kind == eok_question) {
                /* clang narrows each branch of `?:` by itself. */
                an_expr_node_ptr c = ops->variant.operation.operands;
                for (an_expr_node_ptr b = c != NULL ? c->next : NULL; b != NULL; b = b->next) {
                  an_expr_node_ptr w = tidy_as_written(b);
                  a_line_number bline = 0;
                  if (w != NULL && w->type != NULL && w->kind != enk_constant && w->expr_range.start.seq != 0 &&
                      tidy_in_primary(&w->expr_range.start, &bline)) {
                    tidy_report_narrowing(dst, skip_typerefs(w->type), expr->type, w->type, FALSE, (uint32_t)bline,
                                          (uint32_t)w->expr_range.start.column);
                  }
                }
              } else {
                tidy_report_narrowing(dst, src, expr->type, ops->type, constant, (uint32_t)nline, ncol);
              }
            }
          }
          /* bugprone-integer-division: int / int implicitly converted to float/double */
          if (dst->kind == tk_float && src->kind == tk_integer && tidy_int_division(ops, 0) != NULL) {
            tidy_report_int_division(tidy_int_division(ops, 0), nline, ncol);
          }
          /* bugprone-implicit-widening-of-multiplication-result */
          if (dst->kind == tk_integer && !dst->variant.integer.bool_type &&
              src->kind == tk_integer && !src->variant.integer.bool_type &&
              dst->size > src->size && tidy_narrow_multiplication(ops, dst->size) &&
              !(tidy_constant_product(ops) &&
                edg_tidy_option_bool("bugprone-implicit-widening-of-multiplication-result", "IgnoreConstantIntExpr", FALSE))) {
            push_sem_diag(EDG_SEM_IMPLICIT_WIDENING_MUL,
                          "bugprone-implicit-widening-of-multiplication-result",
                          (uint32_t)nline, ncol,
                          "performing an implicit widening conversion to type larger than multiplication result; consider casting one operand before multiplying",
                          NULL);
          }
          /* bugprone-bool-pointer-implicit-conversion: bool* -> bool */
          if (dst->kind == tk_integer && dst->variant.integer.bool_type &&
              src->kind == tk_pointer && !src->variant.pointer.is_reference) {
            a_type_ptr pt = skip_typerefs(src->variant.pointer.type);
            if (pt && pt->kind == tk_integer && pt->variant.integer.bool_type) {
              push_sem_diag(EDG_SEM_BOOL_PTR_IMPLICIT_CONV,
                            "bugprone-bool-pointer-implicit-conversion",
                            (uint32_t)nline, ncol,
                            "dubious check of 'bool *' against 'nullptr', did you mean to dereference it?",
                            NULL);
            }
          }
        }
      }
    }

    /* performance-no-int-to-ptr: casting integer to pointer */
    if (op == eok_cast && ops != NULL && in_prim) {
      a_type_ptr dst = skip_typerefs(expr->type);
      a_type_ptr src = skip_typerefs(ops->type);
      if (dst && dst->kind == tk_pointer && !dst->variant.pointer.is_reference &&
          !dst->variant.pointer.is_rvalue_reference &&
          src && src->kind == tk_integer && !src->variant.integer.bool_type &&
          !src->variant.integer.enum_type) {
        /* A literal address is left alone; anything computed is not. */
        a_constant_ptr c = ops->kind == enk_constant ? ops->variant.constant.ptr : NULL;
        const a_boolean literal = c != NULL && c->kind == ck_integer &&
                                  (c->expr == NULL || c->expr->kind != enk_variable);
        if (!literal) {
          push_sem_diag(EDG_SEM_NO_INT_TO_PTR, "performance-no-int-to-ptr",
                        (uint32_t)eline, ecol,
                        "integer to pointer cast pessimizes optimization opportunities", NULL);
        }
      }
    }

    /* cppcoreguidelines-slicing: value base-class cast (Derived -> Base by value) */
    if (op == eok_base_class_cast && ops != NULL && !expr->is_lvalue && !expr->is_xvalue) {
      a_type_ptr dst = skip_typerefs(expr->type);
      a_type_ptr src = skip_typerefs(ops->type);
      if (dst && (dst->kind == tk_class || dst->kind == tk_struct) &&
          src && is_derived_from(src, dst)) {
        a_line_number sline = 0;
        uint32_t scol = 0;
        if (in_prim) {
          sline = eline;
          scol = ecol;
        } else if (tidy_in_primary(&ops->expr_range.start, &sline)) {
          scol = (uint32_t)ops->expr_range.start.column;
        }
        if (sline > 0) {
          push_sem_diag(EDG_SEM_SLICING, "cppcoreguidelines-slicing",
                        (uint32_t)sline, scol,
                        "slicing object from derived type to base type", NULL);
        }
      }
    }

    /* cppcoreguidelines-slicing: assigning derived class to base class by value */
    if (op == eok_assign && ops != NULL && ops->next != NULL) {
      a_type_ptr lhs_t = skip_typerefs(ops->type);
      an_expr_node_ptr rhs = ops->next;
      for (int guard = 0; rhs && guard < 16; ++guard) {
        if (rhs->kind == enk_operation && rhs->variant.operation.kind != eok_call &&
            rhs->variant.operation.operands != NULL) {
          rhs = rhs->variant.operation.operands;
          continue;
        }
        break;
      }
      a_type_ptr rhs_t = rhs ? skip_typerefs(rhs->type) : NULL;
      if (rhs_t && rhs_t->kind == tk_pointer) rhs_t = skip_typerefs(rhs_t->variant.pointer.type);
      if (is_derived_from(rhs_t, lhs_t)) {
        a_line_number sline = eline;
        uint32_t scol = ecol;
        if (!in_prim && rhs && tidy_in_primary(&rhs->expr_range.start, &sline)) {
          scol = (uint32_t)rhs->expr_range.start.column;
        }
        if (sline > 0) {
          push_sem_diag(EDG_SEM_SLICING, "cppcoreguidelines-slicing",
                        (uint32_t)sline, scol,
                        "slicing object from derived type to base type", NULL);
        }
      }
    }

    /* Call-site checks: bugprone-unused-return-value, performance-move-const-arg, slicing, static-through-instance, string-integer-assignment */
    if ((op == eok_call || op == eok_dot_member_call || op == eok_points_to_member_call) &&
        ops != NULL) {
      an_expr_node_ptr fn_expr = ops;
      while (fn_expr && fn_expr->kind == enk_operation &&
             (fn_expr->variant.operation.kind == eok_parens ||
              fn_expr->variant.operation.kind == eok_cast ||
              fn_expr->variant.operation.kind == eok_address_of)) {
        fn_expr = fn_expr->variant.operation.operands;
      }
      if (fn_expr && fn_expr->kind == enk_routine) {
        tidy_check_parent_call(expr, fn_expr->variant.routine.ptr, g_curr_owner_class);
      }
      a_routine_ptr callee = (fn_expr && fn_expr->kind == enk_routine)
                                 ? fn_expr->variant.routine.ptr
                                 : NULL;
      a_line_number cline = eline;
      uint32_t ccol = ecol;
      a_boolean c_in_prim = in_prim;
      if (!c_in_prim && fn_expr && tidy_in_primary(&fn_expr->expr_range.start, &cline)) {
        c_in_prim = TRUE;
        ccol = (uint32_t)fn_expr->expr_range.start.column;
      }
      if (c_in_prim && callee != NULL) {
        eline = cline;
        ecol = ccol;
        const char *cname = tidy_name(&callee->source_corresp);
        /* performance-move-const-arg: std::move(const_or_trivial) */
        if (cname && strcmp(cname, "move") == 0 && ops->next != NULL) {
          a_namespace_ptr ns = (!callee->source_corresp.is_class_member &&
                                callee->source_corresp.parent_scope &&
                                callee->source_corresp.parent_scope->kind == sck_namespace)
                                   ? callee->source_corresp.parent_scope->variant.assoc_namespace
                                   : NULL;
          const char *nsname = ns ? tidy_name(&ns->source_corresp) : NULL;
          if (nsname && (strcmp(nsname, "std") == 0 || strncmp(nsname, "__", 2) == 0)) {
            an_expr_node_ptr arg = ops->next;
            a_type_ptr at = arg->type;
            if (at != NULL) {
              a_type_qualifier_set aq = f_get_type_qualifiers(at, /*top_level=*/TRUE);
              a_type_ptr abase = skip_typerefs(at);
              if (abase && abase->kind == tk_pointer &&
                  (abase->variant.pointer.is_reference || abase->variant.pointer.is_rvalue_reference)) {
                aq = f_get_type_qualifiers(abase->variant.pointer.type, /*top_level=*/TRUE);
                abase = skip_typerefs(abase->variant.pointer.type);
              }
              a_variable_ptr moved = tidy_variable_of(arg);
              const char *mname = moved ? tidy_name(&moved->source_corresp) : NULL;
              const std::string what = mname ? std::string("variable '") + mname + "'" : std::string("expression");
              const std::string const_msg = "std::move of the const " + what +
                                            " has no effect; remove std::move() or make the variable non-const";
              const std::string trivial_msg = "std::move of the " + what + " of the trivially-copyable type " +
                                              tidy_quoted_type(moved ? moved->type : at) +
                                              " has no effect; remove std::move()";
              if (!edg_tidy_option_bool("performance-move-const-arg", "CheckTriviallyCopyableMove", TRUE) &&
                  (aq & TQ_CONST) == 0) {
                /* only the const form */
              } else if ((aq & TQ_CONST) != 0) {
                push_sem_diag(EDG_SEM_MOVE_CONST_ARG, "performance-move-const-arg",
                              (uint32_t)eline, ecol,
                              const_msg.c_str(),
                              NULL);
              } else if (abase && (abase->kind == tk_integer || abase->kind == tk_float ||
                                   abase->kind == tk_pointer || abase->kind == tk_enum ||
                                   ((abase->kind == tk_class || abase->kind == tk_struct) &&
                                    tidy_trivially_copyable(abase)))) {
                push_sem_diag(EDG_SEM_MOVE_CONST_ARG, "performance-move-const-arg",
                              (uint32_t)eline, ecol,
                              trivial_msg.c_str(),
                              NULL);
              }
            }
          }
        }

        /* cppcoreguidelines-slicing on pass-by-value call arguments */
        a_type_ptr crt = skip_typerefs(callee->type);
        if (crt && crt->kind == tk_routine && crt->variant.routine.extra_info) {
          a_param_type_ptr pt = crt->variant.routine.extra_info->param_type_list;
          an_expr_node_ptr arg = ops->next;
          if (callee->source_corresp.is_class_member &&
              !tidy_is_static_member(callee) && arg) {
            arg = arg->next;
          }
          while (pt && arg) {
            a_type_ptr pbase = skip_typerefs(pt->type);
            if (pbase && (pbase->kind == tk_class || pbase->kind == tk_struct)) {
              an_expr_node_ptr inner = arg;
              for (int guard = 0; inner && guard < 16; ++guard) {
                if (inner->kind == enk_temp_init && inner->variant.init.dynamic_init != NULL) {
                  a_dynamic_init_ptr di = inner->variant.init.dynamic_init;
                  if (di->kind == dik_expression || di->kind == dik_class_result_via_ctor) {
                    inner = di->variant.expression;
                    continue;
                  }
                  if (di->kind == dik_constructor && di->variant.constructor.args != NULL) {
                    inner = di->variant.constructor.args;
                    continue;
                  }
                  if (di->kind == dik_bitwise_copy && di->variant.bitwise_copy.source != NULL) {
                    inner = di->variant.bitwise_copy.source;
                    continue;
                  }
                }
                if (inner->kind == enk_operation &&
                    inner->variant.operation.kind != eok_call &&
                    inner->variant.operation.operands != NULL) {
                  inner = inner->variant.operation.operands;
                  continue;
                }
                break;
              }
              a_type_ptr it = inner ? skip_typerefs(inner->type) : NULL;
              if (it && it->kind == tk_pointer) it = skip_typerefs(it->variant.pointer.type);
              if (it && is_derived_from(it, pbase)) {
                push_sem_diag(EDG_SEM_SLICING, "cppcoreguidelines-slicing",
                              (uint32_t)eline, ecol,
                              "slicing object from derived type to base type in function argument",
                              NULL);
              }
            }
            pt = pt->next;
            arg = arg->next;
          }
        }
      }
    }

    /* A written cast of the array is what the message asks for. */
    const a_boolean cast = (op == eok_cast || op == eok_ref_cast || op == eok_lvalue_cast) && ops != NULL &&
                           expr->expr_range.start.seq != 0 &&
                           (expr->expr_range.start.seq != ops->expr_range.start.seq ||
                            expr->expr_range.start.column != ops->expr_range.start.column);
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
      /* An arm that stays an array is the whole conditional's to decay. */
      if (op != eok_subscript && !cast && !(op == eok_question && tidy_literal_size(expr) != 0)) tidy_report_decay(o);
      tidy_check_expr(o, FALSE);
    }
  }
}

/* Whether an expression reaches memory other than through a plain variable. */
static a_boolean tidy_reaches_memory(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return FALSE;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op == eok_indirect || op == eok_ref_indirect || op == eok_subscript || op == eok_dot_field ||
      op == eok_points_to_field) {
    return TRUE;
  }
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
    if (tidy_reaches_memory(o)) return TRUE;
  }
  return FALSE;
}

/* bugprone-infinite-loop: nothing in the loop can change its condition. */
static void tidy_named_variables(an_expr_node_ptr e, std::vector<a_variable_ptr> &out) {
  if (e == NULL) return;
  if (e->kind == enk_variable) {
    a_variable_ptr v = e->variant.variable.ptr;
    if (std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v);
  } else if (e->kind == enk_operation) {
    for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) tidy_named_variables(o, out);
  } else if (e->kind == enk_constant && e->variant.constant.ptr != NULL) {
    /* A local constant folded into the condition; a global one would count as
       something a call might change. */
    an_expr_node_ptr from = e->variant.constant.ptr->expr;
    if (from == NULL || from->kind != enk_variable) return;
    a_scope_ptr scope = from->variant.variable.ptr->source_corresp.parent_scope;
    if (scope != NULL && (scope->kind == sck_file || scope->kind == sck_namespace ||
                          scope->kind == sck_class_struct_union)) {
      return;
    }
    tidy_named_variables(from, out);
  }
}

static void tidy_check_loop(a_statement_ptr s) {
  if (s->expr == NULL || tidy_reaches_memory(s->expr)) return;
  TidyMutation cond, body;
  cond.expr(s->expr, FALSE);
  if (cond.referenced.empty() || !cond.callees.empty() || cond.leaves) return;
  body.expr(s->expr, FALSE);
  if (s->kind == stmk_for) {
    body.stmt(s->variant.for_loop.statement);
    if (s->variant.for_loop.extra_info != NULL) body.expr(s->variant.for_loop.extra_info->increment, FALSE);
  } else {
    body.stmt(s->variant.loop_statement);
  }
  if (body.leaves) return;
  for (a_routine_ptr r : body.callees) {
    const char *n = tidy_name(&r->source_corresp);
    if (n != NULL && (strcmp(n, "exit") == 0 || strcmp(n, "abort") == 0 || strcmp(n, "_Exit") == 0 ||
                      strcmp(n, "terminate") == 0 || strcmp(n, "longjmp") == 0)) {
      return;
    }
  }
  std::vector<a_variable_ptr> vars;
  tidy_named_variables(s->expr, vars);
  if (vars.empty()) return;
  for (a_variable_ptr v : vars) {
    if ((f_get_type_qualifiers(v->type, TRUE) & TQ_VOLATILE) != 0) return;
    a_type_ptr t = skip_typerefs(v->type);
    if (t->kind == tk_pointer && t->variant.pointer.is_reference) return;
    /* A global may be changed by anything that is called. */
    if (v->address_taken || body.mutated.count(v) || v->storage_class == sc_extern ||
        (v->source_corresp.parent_scope != NULL && (v->source_corresp.parent_scope->kind == sck_file ||
                                                    v->source_corresp.parent_scope->kind == sck_namespace))) {
      return;
    }
  }
  std::string names;
  for (a_variable_ptr v : vars) {
    const char *n = tidy_name(&v->source_corresp);
    if (n == NULL) continue;
    names += (names.empty() ? "" : ", ") + std::string(n);
  }
  const std::string msg =
      "this loop is infinite; none of its condition variables (" + names + ") are updated in the loop body";
  tidy_report(&s->position, "bugprone-infinite-loop", msg.c_str());
}

/* A tuple-like binding's `get<N>` calls initialize the bindings. */
static void tidy_check_bindings(a_variable_ptr container) {
  for (an_il_entity_list_entry_ptr b = container->variant.bindings; b != NULL; b = b->next) {
    a_variable_ptr v = b->entity.kind == iek_variable ? (a_variable_ptr)b->entity.ptr : NULL;
    if (v == NULL || v->init_kind != initk_dynamic) continue;
    /* A tuple-like binding holds a variable of its own, which clang-tidy
       takes for one. */
    tidy_check_length(&v->source_corresp, "variable");
    g_binding_pos = &v->source_corresp.decl_position;
    tidy_check_dynamic_init(v->initializer.dynamic);
    g_binding_pos = NULL;
  }
}

/* cppcoreguidelines-avoid-goto: the token check has each `goto` written here.
   This says which of them only jump forward out of a nested loop, and finds
   the ones a macro wrote; tier2_checks.cc sorts them out. */
static void tidy_check_goto(a_statement_ptr s) {
  a_label_ptr l = s->variant.label.ptr;
  if (l == NULL || l->break_label || l->continue_label || tidy_name(&l->source_corresp) == NULL) return;
  int loops = 0;
  for (a_statement_ptr p = s->parent; p != NULL; p = p->parent) {
    if (p->kind == stmk_for || p->kind == stmk_while || p->kind == stmk_end_test_while ||
        p->kind == stmk_range_based_for) ++loops;
  }
  const a_source_position &to = l->source_corresp.decl_position;
  const a_boolean forward = to.seq > s->position.seq ||
                            (to.seq == s->position.seq && to.column > s->position.column);
  tidy_report(&s->position, "cppcoreguidelines-avoid-goto", "avoid using 'goto' for flow control",
              forward && loops >= 2 ? "exempt" : "goto");
}

/* Whether a `return` in `s` and what follows it gives something other than the local `v`: clang then
   constructs `v` where it stands, not in the caller's object, and its constness costs a copy. */
static a_boolean tidy_returns_other(a_statement_ptr s, a_variable_ptr v, int depth) {
  for (; s != NULL && depth < 64; s = s->next) {
    switch (s->kind) {
      case stmk_return: {
        an_expr_node_ptr rv = s->expr;
        a_dynamic_init_ptr d = s->variant.return_dynamic_init;
        if (rv == NULL && d != NULL) {
          if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) rv = d->variant.expression;
          else if (d->kind == dik_constructor) rv = d->variant.constructor.args;
        }
        if (!s->compiler_generated && tidy_variable_of(rv) != v) return TRUE;
        break;
      }
      case stmk_block:
        if (tidy_returns_other(s->variant.block.statements, v, depth + 1)) return TRUE;
        break;
      case stmk_if:
        if (tidy_returns_other(s->variant.if_stmt.then_statement, v, depth + 1) ||
            tidy_returns_other(s->variant.if_stmt.else_statement, v, depth + 1)) return TRUE;
        break;
      case stmk_while:
      case stmk_end_test_while:
        if (tidy_returns_other(s->variant.loop_statement, v, depth + 1)) return TRUE;
        break;
      case stmk_for:
        if (tidy_returns_other(s->variant.for_loop.statement, v, depth + 1)) return TRUE;
        break;
      case stmk_range_based_for:
        if (tidy_returns_other(s->variant.range_based_for_loop.statement, v, depth + 1)) return TRUE;
        break;
      case stmk_switch:
        if (tidy_returns_other(s->variant.switch_stmt.body_statement, v, depth + 1)) return TRUE;
        break;
      default:
        break;
    }
  }
  return FALSE;
}

/* The same, from the declaration of `v` to the end of the block it is declared in. */
static a_boolean tidy_not_returned_in_place(a_statement_ptr ret, a_variable_ptr v) {
  for (a_statement_ptr p = ret->parent; p != NULL; p = p->parent) {
    if (p->kind != stmk_block) continue;
    for (a_statement_ptr s = p->variant.block.statements; s != NULL; s = s->next) {
      a_boolean declares = s->kind == stmk_init && s->variant.dynamic_init != NULL &&
                           s->variant.dynamic_init->variable == v;
      if (s->kind == stmk_decl) {
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          declares |= en->entity.kind == iek_variable && (a_variable_ptr)en->entity.ptr == v;
        }
      }
      if (declares) return tidy_returns_other(s, v, 0);
    }
  }
  return FALSE;
}

static void tidy_check_stmt(a_statement_ptr stmt) {
  for (a_statement_ptr s = stmt; s != NULL; s = s->next) {
    for (const SemExtension &e : sem_extensions()) {
      if (e.statement != NULL) e.statement(s);
    }
    switch (s->kind) {
      case stmk_block:
        tidy_check_stmt(s->variant.block.statements);
        break;
      case stmk_expr:
        /* bugprone-undelegated-constructor: calling OwnClass(...) as a temporary inside OwnClass ctor */
        if (g_curr_routine && g_curr_routine->special_kind == sfk_constructor &&
            g_curr_owner_class != NULL && s->expr != NULL) {
          an_expr_node_ptr e = s->expr;
          if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
          if (e && e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
              e->variant.init.dynamic_init->kind == dik_constructor) {
            a_routine_ptr tc = e->variant.init.dynamic_init->variant.constructor.ptr;
            if (tc && tc->source_corresp.is_class_member &&
                (parent_class_of(tc) == g_curr_owner_class ||
                 is_derived_from(g_curr_owner_class, (a_type_ptr)parent_class_of(tc)))) {
              a_line_number uline = 0;
              if (tidy_in_primary(&s->position, &uline)) {
                push_sem_diag(EDG_SEM_UNDELEGATED_CTOR, "bugprone-undelegated-constructor",
                              (uint32_t)uline, (uint32_t)s->position.column,
                              "did you intend to call a delegated constructor? A temporary object is created here instead",
                              NULL);
              }
            }
          }
        }
        tidy_check_unused_raii(s);
        tidy_check_expr(s->expr, !s->compiler_generated);
        break;
      case stmk_decl:
        if (g_local_vars != NULL) {
          for (an_il_entity_list_entry_ptr en = s->variant.decl.entities;
               en != NULL; en = en->next) {
            if (en->entity.kind == iek_variable && en->entity.ptr != NULL) {
              g_local_vars->push_back((a_variable_ptr)en->entity.ptr);
            }
          }
        }
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          a_variable_ptr v = en->entity.kind == iek_variable ? (a_variable_ptr)en->entity.ptr : NULL;
          if (v != NULL && v->is_struct_binding_container) tidy_check_bindings(v);
        }
        break;
      case stmk_goto:
        tidy_check_goto(s);
        break;
      case stmk_switch_case:
        if (s->variant.switch_case.extra_info != NULL) {
          tidy_check_constant(s->variant.switch_case.extra_info->case_value);
        }
        break;
      case stmk_init: {
        a_dynamic_init_ptr di = s->variant.dynamic_init;
        if (di != NULL && di->kind == dik_expression && !di->is_braced_initializer &&
            !(di->variable != NULL && di->variable->has_direct_braced_initializer)) {
          tidy_check_signed_char_store(di->variant.expression);
        }
        tidy_check_dynamic_init(s->variant.dynamic_init);
        break;
      }
      case stmk_return: {
        /* performance-no-automatic-move: returning a const non-trivial local variable */
        an_expr_node_ptr rv = s->expr;
        if (rv == NULL && s->variant.return_dynamic_init != NULL) {
          a_dynamic_init_ptr rdi = s->variant.return_dynamic_init;
          if (rdi->kind == dik_expression || rdi->kind == dik_class_result_via_ctor) {
            rv = rdi->variant.expression;
          } else if (rdi->kind == dik_constructor) {
            rv = rdi->variant.constructor.args;
          }
        }
        an_expr_node_ptr inner = rv;
        for (int g = 0; inner && g < 8; ++g) {
          if (inner->kind == enk_operation && inner->variant.operation.kind != eok_call &&
              inner->variant.operation.operands != NULL) {
            inner = inner->variant.operation.operands;
            continue;
          }
          break;
        }
        if (inner && inner->kind == enk_variable && inner->variant.variable.ptr != NULL) {
          a_variable_ptr lv = inner->variant.variable.ptr;
          if (!lv->is_this_parameter &&
              lv->storage_class != sc_static && lv->type != NULL) {
            a_type_qualifier_set lq = f_get_type_qualifiers(lv->type, /*top_level=*/TRUE);
            a_type_ptr lbase = skip_typerefs(lv->type);
            a_type_ptr result = g_curr_routine != NULL
                                    ? skip_typerefs(g_curr_routine->type)->variant.routine.return_type : NULL;
            if ((lq & TQ_CONST) != 0 && lbase != NULL &&
                (lv->is_parameter || result == NULL || skip_typerefs(result) != lbase || tidy_not_returned_in_place(s, lv)) &&
                (lbase->kind == tk_class || lbase->kind == tk_struct) &&
                !tidy_trivially_copyable(lbase) && !tidy_type_allowed("performance-no-automatic-move", lv->type)) {
              a_line_number rline = 0;
              if (tidy_in_primary(&s->position, &rline)) {
                const char *vname = tidy_name(&lv->source_corresp);
                char msg[512];
                snprintf(msg, sizeof(msg),
                         "constness of '%s' prevents automatic move",
                         vname ? vname : "variable");
                push_sem_diag(EDG_SEM_NO_AUTOMATIC_MOVE, "performance-no-automatic-move",
                              (uint32_t)rline, (uint32_t)s->position.column, msg, vname);
              }
            }
          }
        }
        /* `return Type();` value-initializes: no arguments to see. */
        if (s->variant.return_dynamic_init != NULL && g_curr_routine != NULL) {
          a_dynamic_init_ptr di = s->variant.return_dynamic_init;
          a_type_ptr rft = skip_typerefs(g_curr_routine->type);
          a_type_ptr rret = rft != NULL && rft->kind == tk_routine
                                ? skip_typerefs(rft->variant.routine.return_type) : NULL;
          const a_boolean empty_ctor = di->kind == dik_constructor && di->variant.constructor.args == NULL &&
                                       di->variant.constructor.ptr != NULL &&
                                       !di->variant.constructor.ptr->is_explicit_constructor;
          a_line_number rline = 0;
          if (rret != NULL && (rret->kind == tk_class || rret->kind == tk_struct || rret->kind == tk_union) &&
              (empty_ctor || di->kind == dik_zero) && !g_curr_routine->has_deducible_return_type &&
              tidy_in_primary(&s->position, &rline)) {
            /* tier2_checks.cc keeps the `return Type(` of the declared type. */
            push_sem_diag(EDG_SEM_RETURN_BRACED_INIT, "modernize-return-braced-init-list",
                          (uint32_t)rline, (uint32_t)s->position.column,
                          "avoid repeating the return type from the declaration; use a braced initializer list instead",
                          NULL);
          }
        }
        /* A literal class built from constants is folded to one, with no
           constructor left to ask; tier2_checks.cc still wants `return Type(`. */
        if (s->variant.return_dynamic_init != NULL && s->variant.return_dynamic_init->kind == dik_constant &&
            g_curr_routine != NULL && !g_curr_routine->has_deducible_return_type) {
          a_type_ptr rft = skip_typerefs(g_curr_routine->type);
          a_type_ptr rret = rft != NULL && rft->kind == tk_routine
                                ? skip_typerefs(rft->variant.routine.return_type) : NULL;
          a_line_number rline = 0;
          if (rret != NULL && (rret->kind == tk_class || rret->kind == tk_struct) &&
              tidy_in_primary(&s->position, &rline)) {
            push_sem_diag(EDG_SEM_RETURN_BRACED_INIT, "modernize-return-braced-init-list",
                          (uint32_t)rline, (uint32_t)s->position.column,
                          "avoid repeating the return type from the declaration; use a braced initializer list instead",
                          tidy_name(&rret->source_corresp));
          }
        }
        /* modernize-return-braced-init-list: `return Type(args...);` */
        if (s->variant.return_dynamic_init != NULL &&
            s->variant.return_dynamic_init->kind == dik_constructor &&
            s->variant.return_dynamic_init->variant.constructor.args != NULL &&
            g_curr_routine != NULL) {
          a_routine_ptr rctor = s->variant.return_dynamic_init->variant.constructor.ptr;
          a_type_ptr rft = skip_typerefs(g_curr_routine->type);
          a_type_ptr rret = (rft && rft->kind == tk_routine)
                                ? skip_typerefs(rft->variant.routine.return_type)
                                : NULL;
          if (rctor && rctor->source_corresp.is_class_member &&
              !rctor->is_explicit_constructor &&
              !g_curr_routine->has_deducible_return_type &&
              parent_class_of(rctor) == rret &&
              s->expr == NULL) {
            a_line_number rline = 0;
            if (tidy_in_primary(&s->position, &rline)) {
              push_sem_diag(EDG_SEM_RETURN_BRACED_INIT, "modernize-return-braced-init-list",
                            (uint32_t)rline, (uint32_t)s->position.column,
                            "avoid repeating the return type from the declaration; use a braced initializer list instead",
                            tidy_sized_std_container(rret, rctor) ? "<sized>" : tidy_name(&rret->source_corresp));
            }
          }
        }
        /* Lambdas and `auto` functions that return void, which the token pass does not see. */
        if (s->expr != NULL && s->expr->type != NULL && skip_typerefs(s->expr->type)->kind == tk_void &&
            !s->compiler_generated && g_curr_routine != NULL &&
            skip_typerefs(skip_typerefs(g_curr_routine->type)->variant.routine.return_type)->kind == tk_void &&
            edg_tidy_option_bool("readability-avoid-return-with-void-value", "StrictMode", TRUE)) {
          tidy_report(&s->position, "readability-avoid-return-with-void-value",
                      "return statement within a void function should not have a specified return value");
        }
        tidy_report_decay(s->expr);
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        if (s->variant.return_dynamic_init) tidy_check_dynamic_init(s->variant.return_dynamic_init);
        break;
      }
      case stmk_if: {
        if (s->expr) {
          /* bugprone-bool-pointer-implicit-conversion: `if (bool_ptr)` (not explicit `bp != nullptr`) */
          an_expr_node_ptr ce = s->expr;
          a_boolean is_explicit_cmp = (ce->kind == enk_operation &&
                                       (ce->variant.operation.kind == eok_ne ||
                                        ce->variant.operation.kind == eok_eq) &&
                                       ce->variant.operation.operands != NULL &&
                                       ce->variant.operation.operands->next != NULL &&
                                       ce->variant.operation.operands->next->expr_range.start.seq != 0);
          /* Not when the branch goes on to use the pointer. */
          an_expr_node_ptr named = ce;
          uint32_t named_col = 0;
          for (int g = 0; named != NULL && g < 8; ++g) {
            if (named->expr_range.start.seq != 0) named_col = (uint32_t)named->expr_range.start.column;
            if (named->kind != enk_operation || named->variant.operation.kind == eok_call) break;
            named = named->variant.operation.operands;
          }
          a_variable_ptr tested = named != NULL && named->kind == enk_variable ? named->variant.variable.ptr : NULL;
          if (tested != NULL && s->variant.if_stmt.then_statement != NULL) {
            TidyMutation then_uses;
            then_uses.stmt(s->variant.if_stmt.then_statement);
            if (then_uses.referenced.count(tested)) is_explicit_cmp = TRUE;
          }
          if (!is_explicit_cmp) {
            for (int g = 0; ce && g < 8; ++g) {
              a_type_ptr ct = skip_typerefs(ce->type);
              if (ct && ct->kind == tk_pointer && !ct->variant.pointer.is_reference) {
                a_type_ptr pt = skip_typerefs(ct->variant.pointer.type);
                if (pt && pt->kind == tk_integer && pt->variant.integer.bool_type) {
                  a_line_number iline = 0;
                  if (tidy_in_primary(&s->position, &iline)) {
                    push_sem_diag(EDG_SEM_BOOL_PTR_IMPLICIT_CONV,
                                  "bugprone-bool-pointer-implicit-conversion",
                                  (uint32_t)iline,
                                  named_col != 0 ? named_col : (uint32_t)s->position.column,
                                  "dubious check of 'bool *' against 'nullptr', did you mean to dereference it?",
                                  NULL);
                  }
                  break;
                }
              }
              if (ce->kind == enk_operation && ce->variant.operation.kind != eok_call &&
                  ce->variant.operation.operands != NULL) {
                ce = ce->variant.operation.operands;
                continue;
              }
              break;
            }
          }
          tidy_check_expr(s->expr, FALSE);
        }
        tidy_check_stmt(s->variant.if_stmt.then_statement);
        tidy_check_stmt(s->variant.if_stmt.else_statement);
        break;
      }
      case stmk_while:
      case stmk_end_test_while: {
        tidy_check_loop(s);
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        tidy_check_stmt(s->variant.loop_statement);
        break;
      }
      case stmk_range_based_for: {
        /* performance-for-range-copy: range-for variable copied by value for non-trivial class */
        if (s->variant.range_based_for_loop.extra_info != NULL) {
          a_variable_ptr iv = s->variant.range_based_for_loop.extra_info->iterator;
          if (iv != NULL && !iv->compiler_generated && iv->type != NULL) {
            g_range_vars.insert(iv);
            a_type_ptr it = skip_typerefs(iv->type);
            TidyMutation body;
            body.stmt(s->variant.range_based_for_loop.statement);
            const a_boolean all_autos = edg_tidy_option_bool("performance-for-range-copy", "WarnOnAllAutoCopies", FALSE);
            const a_boolean const_var = (f_get_type_qualifiers(iv->type, TRUE) & TQ_CONST) != 0;
            const a_boolean as_const = all_autos ? iv->declared_with_auto_type_specifier : const_var;
            if (it != NULL && (it->kind == tk_class || it->kind == tk_struct) &&
                !is_trivially_copyable_type(it) && !tidy_type_allowed("performance-for-range-copy", iv->type) &&
                (as_const || (!const_var && !body.mutated.count(iv)))) {
              a_line_number fline = 0;
              if (tidy_in_primary(&iv->source_corresp.decl_position, &fline)) {
                const char *iname = tidy_name(&iv->source_corresp);
                const a_boolean is_const = as_const;
                push_sem_diag(EDG_SEM_FOR_RANGE_COPY, "performance-for-range-copy",
                              (uint32_t)fline, (uint32_t)iv->source_corresp.decl_position.column,
                              is_const
                                  ? "the loop variable's type is not a reference type; this creates a copy in each iteration; consider making this a reference"
                                  : "loop variable is copied but only used as const reference; consider making it a const reference",
                              iname);
              }
            }
          }
        }
        a_range_based_for_loop_ptr x = s->variant.range_based_for_loop.extra_info;
        if (x != NULL) {
          if (x->iterator != NULL && !x->iterator->compiler_generated) {
            tidy_check_length(&x->iterator->source_corresp, "variable");
          }
          tidy_check_stmt(x->initialization);
          if (x->range != NULL && x->range->init_kind == initk_dynamic) {
            tidy_check_dynamic_init(x->range->initializer.dynamic);
          }
          if (x->iterator != NULL && x->iterator->is_struct_binding_container) tidy_check_bindings(x->iterator);
        }
        tidy_check_stmt(s->variant.range_based_for_loop.statement);
        break;
      }
      case stmk_for:
        tidy_check_loop(s);
        if (s->variant.for_loop.extra_info) {
          tidy_check_stmt(s->variant.for_loop.extra_info->initialization);
          if (s->variant.for_loop.extra_info->increment) {
            tidy_check_expr(s->variant.for_loop.extra_info->increment, FALSE);
          }
        }
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        tidy_check_stmt(s->variant.for_loop.statement);
        break;
      case stmk_switch:
        if (s->expr) {
          an_expr_node_ptr on = tidy_as_written(s->expr);
          a_type_ptr t = on != NULL && on->type != NULL ? skip_typerefs(on->type) : NULL;
          if (t != NULL && t->kind == tk_integer && t->variant.integer.enum_type) {
            tidy_report(&s->position, "bugprone-switch-missing-default-case", "enum", NULL);
          }
          tidy_check_expr(s->expr, FALSE);
        }
        tidy_check_stmt(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          tidy_check_stmt(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
            a_line_number pline = 0;
            if (h->parameter != NULL && tidy_in_primary(&h->parameter->source_corresp.decl_position, &pline)) {
              tidy_check_length(&h->parameter->source_corresp, "exception variable");
            }
            if (h->parameter != NULL && h->parameter->type != NULL) {
              a_type_ptr ht = skip_typerefs(h->parameter->type);
              a_line_number hline = 0;
              if (ht != NULL && tidy_in_primary(&h->catch_position, &hline)) {
                if (ht->kind == tk_pointer && !ht->variant.pointer.is_reference &&
                    !ht->variant.pointer.is_rvalue_reference) {
                  a_type_ptr pointee = skip_typerefs(ht->variant.pointer.type);
                  if (!(pointee->kind == tk_integer && pointee->size == 1))
                  push_sem_diag(EDG_SEM_THROW_VAL_CATCH_REF,
                                "misc-throw-by-value-catch-by-reference",
                                (uint32_t)hline, (uint32_t)h->catch_position.column,
                                "catch handler catches a pointer value; should throw a non-pointer value and catch by reference instead",
                                NULL);
                } else if ((ht->kind == tk_class || ht->kind == tk_struct) &&
                           (!is_trivially_copyable_type(ht) ||
                            (edg_tidy_option_bool("misc-throw-by-value-catch-by-reference", "WarnOnLargeObject", FALSE) &&
                             (long long)ht->size * 8 >
                                 edg_tidy_option_int("misc-throw-by-value-catch-by-reference", "MaxSize", 64)))) {
                  push_sem_diag(EDG_SEM_THROW_VAL_CATCH_REF,
                                "misc-throw-by-value-catch-by-reference",
                                (uint32_t)hline, (uint32_t)h->catch_position.column,
                                "catch handler catches by value; should catch by reference instead",
                                NULL);
                }
              }
            }
            tidy_check_stmt(h->statement);
          }
        }
        break;
      default:
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        break;
    }
  }
}

static a_boolean is_empty_block_body(a_statement_ptr body) {
  if (body == NULL) return TRUE;
  if (body->kind == stmk_block) {
    for (a_statement_ptr s = body->variant.block.statements; s != NULL; s = s->next) {
      if (s->compiler_generated) continue;
      if (s->kind == stmk_empty) continue;
      if (s->kind == stmk_return && s->expr == NULL) continue;
      if (s->kind == stmk_block && is_empty_block_body(s)) continue;
      return FALSE;
    }
    return TRUE;
  }
  return FALSE;
}

/* bugprone-unused-local-non-trivial-variable looks only at these types. */
static bool tidy_unused_local_type(a_type_ptr t) {
  std::string name;
  const char *own = tidy_name(&t->source_corresp);
  if (own == NULL) return false;
  name = std::string(own).substr(0, std::string(own).find('<'));
  for (a_scope_ptr p = t->source_corresp.parent_scope; p != NULL && p->kind == sck_namespace;) {
    a_namespace_ptr ns = p->variant.assoc_namespace;
    if (ns == NULL) break;
    const char *n = tidy_name(&ns->source_corresp);
    /* The library's inline namespaces, such as __cxx11, are not written. */
    if (n != NULL && strncmp(n, "__", 2) != 0) name = std::string(n) + "::" + name;
    p = ns->source_corresp.parent_scope;
  }
  name = "::" + name;
  const char *excluded = edg_tidy_option("bugprone-unused-local-non-trivial-variable", "ExcludeTypes");
  const char *set = edg_tidy_option("bugprone-unused-local-non-trivial-variable", "IncludeTypes");
  const std::string list = set != NULL ? set
      : "::std::.*mutex;::std::future;::std::basic_string;::std::basic_regex;::std::basic_istringstream;"
        "::std::basic_stringstream;::std::bitset;::std::filesystem::path";
  auto in = [&](const std::string &patterns) {
    for (size_t at = 0; at < patterns.size();) {
      size_t end = patterns.find(';', at);
      if (end == std::string::npos) end = patterns.size();
      if (end > at && edg_tidy_regex_found(("^(" + patterns.substr(at, end - at) + ")$").c_str(), name.c_str())) {
        return true;
      }
      at = end + 1;
    }
    return false;
  };
  if (excluded != NULL && in(excluded)) return false;
  return in(list);
}

static void tidy_check_local_var_list(const std::vector<a_variable_ptr> &locals) {
  for (a_variable_ptr lv : locals) {
    if (lv == NULL || lv->compiler_generated || lv->is_parameter || lv->is_this_parameter) continue;
    if (lv->storage_class == sc_extern || lv->storage_class == sc_static) {
      a_line_number line = 0;
      if (tidy_in_primary(&lv->source_corresp.decl_position, &line)) {
        tidy_check_length(&lv->source_corresp, "variable");
      }
      continue;
    }
    a_line_number lvline = 0;
    if (!tidy_in_primary(&lv->source_corresp.decl_position, &lvline)) continue;
    uint32_t lvcol = (uint32_t)lv->source_corresp.decl_position.column;
    const char *lvname = tidy_name(&lv->source_corresp);
    a_type_ptr lvt = skip_typerefs(lv->type);
    if (!lvt) continue;
    tidy_check_length(&lv->source_corresp, "variable");

    /* cppcoreguidelines-pro-type-member-init: a record left uninitialized */
    if (lv->init_kind == initk_none && (lvt->kind == tk_class || lvt->kind == tk_struct)) {
      /* clang-tidy passes over `typedef struct { ... } T;`. */
      if (tidy_needs_init(lvt) &&
          !(lvt->source_corresp.name != NULL && symbol_for(lvt) != NULL && is_unnamed_tag_symbol(symbol_for(lvt)))) {
        char msg[256];
        snprintf(msg, sizeof(msg), "uninitialized record type: '%s'", lvname ? lvname : "?");
        push_sem_diag(EDG_SEM_PLAIN, "cppcoreguidelines-pro-type-member-init",
                      (uint32_t)lvline, lvcol, msg, "record");
      }
    }

    /* cppcoreguidelines-init-variables: uninitialized scalar/pointer local */
    if (lv->init_kind == initk_none && lv->source_corresp.decl_position.macro_context == 0 &&
        (lvt->kind == tk_integer || lvt->kind == tk_float ||
         (lvt->kind == tk_pointer && !lvt->variant.pointer.is_reference))) {
      char msg[512];
      snprintf(msg, sizeof(msg), "variable '%s' is not initialized",
               lvname ? lvname : "<unnamed>");
      /* What the fix writes: nothing for an enum. */
      const char *value = "";
      if (lvt->kind == tk_pointer) {
        value = C_dialect == C_dialect_cplusplus ? " = nullptr" : " = NULL";
      } else if (lvt->kind == tk_float) {
        value = " = NAN";
      } else if (lvt->variant.integer.bool_type) {
        value = " = false";
      } else if (!lvt->variant.integer.enum_type) {
        value = " = 0";
      }
      push_sem_diag(EDG_SEM_INIT_VARIABLES, "cppcoreguidelines-init-variables",
                    (uint32_t)lvline, lvcol, msg, value);
    }

    /* bugprone-unused-local-non-trivial-variable */
    if ((lvt->kind == tk_class || lvt->kind == tk_struct) &&
        !tidy_trivially_copyable(lvt) &&
        !lv->source_corresp.maybe_unused &&
        !lv->used && !lv->address_taken &&
        lvname && lvname[0] && tidy_unused_local_type(lvt)) {
      char msg[512];
      snprintf(msg, sizeof(msg), "unused local variable '%s' of type %s", lvname,
               tidy_quoted_type(lv->type).c_str());
      push_sem_diag(EDG_SEM_UNUSED_LOCAL_NON_TRIVIAL,
                    "bugprone-unused-local-non-trivial-variable",
                    (uint32_t)lvline, lvcol, msg, lvname);
    }

  }
}

/* ---- Checks over a whole function body ---- */

static std::vector<a_routine_ptr> *g_graph_order = NULL;
static std::unordered_map<const void *, std::vector<a_routine_ptr>> *g_graph = NULL;


/* Which parameters each full expression brings together. */
struct TidyParamUse {
  std::vector<std::unordered_set<const void *>> together;
  std::vector<std::pair<std::string, const void *>> passed, member; /* callee/index or field name */
  std::unordered_set<const void *> returned;

  void calls(an_expr_node_ptr e) {
    if (e == NULL) return;
    if (e->kind == enk_object_lifetime) { calls(e->variant.object_lifetime.expr); return; }
    if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL) {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d->kind == dik_constructor) {
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) calls(a);
      } else if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
        calls(d->variant.expression);
      }
      return;
    }
    if (e->kind != enk_operation) return;
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr ops = e->variant.operation.operands;
    if ((op == eok_call || op == eok_dot_member_call || op == eok_points_to_member_call) &&
        ops != NULL && ops->kind == enk_routine) {
      int index = 0;
      an_expr_node_ptr first = op == eok_call || ops->next == NULL ? ops->next : ops->next->next;
      for (an_expr_node_ptr a = first; a != NULL; a = a->next, ++index) {
        if (a_variable_ptr v = tidy_variable_of(a)) {
          char key[64];
          snprintf(key, sizeof(key), "%p/%d", (void *)ops->variant.routine.ptr, index);
          passed.emplace_back(key, v);
        }
      }
    }
    if ((op == eok_dot_field || op == eok_points_to_field) && ops != NULL && ops->next != NULL &&
        ops->next->kind == enk_field) {
      const char *fn = tidy_name(&ops->next->variant.field.ptr->source_corresp);
      a_variable_ptr v = tidy_variable_of(ops);
      if (fn != NULL && v != NULL) member.emplace_back(fn, v);
    }
    if ((op == eok_dot_member_call || op == eok_points_to_member_call) && ops != NULL &&
        ops->kind == enk_routine && ops->next != NULL && ops->variant.routine.ptr->special_kind == sfk_none) {
      const char *fn = tidy_name(&ops->variant.routine.ptr->source_corresp);
      a_variable_ptr v = tidy_variable_of(ops->next);
      if (fn != NULL && v != NULL) member.emplace_back(fn, v);
    }
    /* A class assigned: clang calls the one `operator=` for both. */
    if (op == eok_assign && ops != NULL && ops->next != NULL && e->type != NULL &&
        tidy_is_class(skip_typerefs(e->type))) {
      if (a_variable_ptr v = tidy_variable_of(ops->next)) {
        char key[64];
        snprintf(key, sizeof(key), "=%p", (void *)skip_typerefs(e->type));
        passed.emplace_back(key, v);
      }
    }
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) calls(o);
  }

  void full(an_expr_node_ptr e) {
    if (e == NULL) return;
    TidyMutation m;
    m.expr(e, FALSE);
    together.push_back(m.referenced);
    calls(e);
  }
  void init(a_dynamic_init_ptr d) {
    if (d == NULL) return;
    TidyMutation m;
    m.dinit(d);
    together.push_back(m.referenced);
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) calls(d->variant.expression);
    if (d->kind == dik_constructor) {
      for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) calls(a);
    }
  }
  void stmt(a_statement_ptr s) {
    for (; s != NULL; s = s->next) {
      switch (s->kind) {
        case stmk_block: stmt(s->variant.block.statements); break;
        case stmk_init: init(s->variant.dynamic_init); break;
        case stmk_return:
          full(s->expr);
          init(s->variant.return_dynamic_init);
          if (a_variable_ptr v = tidy_variable_of(s->expr)) returned.insert(v);
          break;
        case stmk_if:
          full(s->expr);
          stmt(s->variant.if_stmt.then_statement);
          stmt(s->variant.if_stmt.else_statement);
          break;
        case stmk_while:
        case stmk_end_test_while:
          full(s->expr);
          stmt(s->variant.loop_statement);
          break;
        case stmk_for:
          if (s->variant.for_loop.extra_info != NULL) {
            stmt(s->variant.for_loop.extra_info->initialization);
            full(s->variant.for_loop.extra_info->increment);
          }
          full(s->expr);
          stmt(s->variant.for_loop.statement);
          break;
        case stmk_range_based_for: {
          a_range_based_for_loop_ptr x = s->variant.range_based_for_loop.extra_info;
          if (x != NULL && x->range != NULL && x->range->init_kind == initk_dynamic) init(x->range->initializer.dynamic);
          stmt(s->variant.range_based_for_loop.statement);
          break;
        }
        case stmk_switch: full(s->expr); stmt(s->variant.switch_stmt.body_statement); break;
        case stmk_try_block:
          if (s->variant.try_block != NULL) {
            stmt(s->variant.try_block->statement);
            for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) stmt(h->statement);
          }
          break;
        default: full(s->expr); break;
      }
    }
  }

  bool used_together(const void *a, const void *b) const {
    for (const auto &t : together) {
      if (t.count(a) && t.count(b)) return true;
    }
    for (const auto *list : {&passed, &member}) {
      for (const auto &x : *list) {
        if (x.second != a) continue;
        for (const auto &y : *list) {
          if (y.second == b && y.first == x.first) return true;
        }
      }
    }
    return returned.count(a) && returned.count(b);
  }
};

static a_boolean tidy_arithmetic(a_type_ptr t) {
  return (t->kind == tk_integer && !t->variant.integer.enum_type) || t->kind == tk_float;
}

static bool tidy_swap_ignored(a_variable_ptr p) {
  const char *n = tidy_name(&p->source_corresp);
  const char *check = "bugprone-easily-swappable-parameters";
  if (n == NULL || !n[0]) {
    /* `""` in the list is an unnamed one. */
    const char *set = edg_tidy_option(check, "IgnoredParameterNames");
    return set == NULL || strstr(set, "\"\"") != NULL;
  }
  for (const std::string &x : tidy_option_items(
           check, "IgnoredParameterNames",
           "iterator;Iterator;begin;Begin;end;End;first;First;last;Last;lhs;LHS;rhs;RHS")) {
    if (x == n) return true;
  }
  const std::string t = tidy_type_str(p->type, FALSE, NULL);
  for (const std::string &x : tidy_option_items(
           check, "IgnoredParameterTypeSuffixes",
           "bool;Bool;_Bool;it;It;iterator;Iterator;inputit;InputIt;forwardit;ForwardIt;bidirit;BidirIt;"
           "constiterator;const_iterator;Const_Iterator;Constiterator;ConstIterator;RandomIt;randomit;"
           "random_access_iterator;ReverseIt;reverse_iterator;reverse_const_iterator;ConstReverseIterator;"
           "Const_Reverse_Iterator;const_reverse_iterator;Constreverseiterator;constreverseiterator")) {
    if (t.size() >= x.size() && t.compare(t.size() - x.size(), x.size(), x) == 0) return true;
  }
  return false;
}

/* The type as written out, with no `const`, `volatile` or `__restrict` at any
   level, and no spaces. */
static std::string tidy_without_qualifiers(a_type_ptr t) {
  const std::string s = tidy_type_str(t, TRUE, NULL);
  std::string out, word;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_')) {
      word += s[i];
      continue;
    }
    if (word != "const" && word != "volatile" && word != "__restrict") out += word;
    word.clear();
    if (i < s.size() && s[i] != ' ') out += s[i];
  }
  return out;
}

/* 0 not mixable, 1 the same type as written, 2 the same kind of values, 3 convertible. */
static int tidy_mix(a_type_ptr a, a_type_ptr b) {
  const std::string wa = tidy_type_str(a, FALSE, NULL), wb = tidy_type_str(b, FALSE, NULL);
  if (wa == wb) return 1;
  if (tidy_type_str(a, TRUE, NULL) == tidy_type_str(b, TRUE, NULL)) return 2;
  if (edg_tidy_option_bool("bugprone-easily-swappable-parameters", "QualifiersMix", FALSE) &&
      tidy_without_qualifiers(a) == tidy_without_qualifiers(b)) {
    return 2;
  }
  a_type_ptr ca = skip_typerefs(a), cb = skip_typerefs(b);
  auto by_cref = [](a_type_ptr t, a_type_ptr *under) {
    if (t->kind != tk_pointer || !t->variant.pointer.is_reference) return false;
    if ((f_get_type_qualifiers(t->variant.pointer.type, FALSE) & TQ_CONST) == 0) return false;
    *under = skip_typerefs(t->variant.pointer.type);
    return true;
  };
  auto lref = [](a_type_ptr t) { return t->kind == tk_pointer && t->variant.pointer.is_reference &&
                                        !t->variant.pointer.is_rvalue_reference; };
  if (lref(ca) && lref(cb)) {
    a_type_ptr x = skip_typerefs(ca->variant.pointer.type), y = skip_typerefs(cb->variant.pointer.type);
    return tidy_arithmetic(x) && tidy_arithmetic(y) && x != y ? 3 : 0;
  }
  /* `int` and `const long` convert, but their qualifiers do not mix. */
  if (!edg_tidy_option_bool("bugprone-easily-swappable-parameters", "QualifiersMix", FALSE) &&
      ca->kind != tk_pointer && cb->kind != tk_pointer &&
      f_get_type_qualifiers(a, TRUE) != f_get_type_qualifiers(b, TRUE)) {
    return 0;
  }
  a_type_ptr ua = ca, ub = cb;
  const bool ra = by_cref(ca, &ua), rb = by_cref(cb, &ub);
  if (ra != rb && ua == ub) return 2;
  return tidy_arithmetic(ua) && tidy_arithmetic(ub) && ua != ub ? 3 : 0;
}

/* One character of difference at the start or the end: `width1`, `width2`. */
static bool tidy_alike_names(const char *a, const char *b) {
  if (a == NULL || b == NULL) return false; /* an unnamed parameter */
  const size_t la = strlen(a), lb = strlen(b), big = la > lb ? la : lb;
  const long long apart = edg_tidy_option_int("bugprone-easily-swappable-parameters",
                                              "NamePrefixSuffixSilenceDissimilarityThreshold", 1);
  if (big <= (size_t)apart || apart <= 0) return false;
  size_t pre = 0, suf = 0;
  while (a[pre] && a[pre] == b[pre]) ++pre;
  while (suf < la && suf < lb && a[la - 1 - suf] == b[lb - 1 - suf]) ++suf;
  return big - pre <= (size_t)apart || big - suf <= (size_t)apart;
}

/* `invoker`: a lambda's conversion to a function pointer, whose `__invoke` has
   the parameters and no body to use them in. */
static void tidy_check_swappable(a_routine_ptr rout, a_scope_ptr fscope, a_boolean invoker = FALSE) {
  std::vector<a_variable_ptr> ps;
  for (a_variable_ptr p = fscope->variant.routine.parameters; p != NULL; p = p->next) {
    if (!p->is_this_parameter && !p->compiler_generated) ps.push_back(p);
  }
  if (ps.size() < 2) return;
  /* An operator of two operands is left alone, `operator()` too. */
  if (!invoker && ps.size() == 2 && rout->special_kind == sfk_operator) return;
  const char *check = "bugprone-easily-swappable-parameters";
  const a_boolean conversions = edg_tidy_option_bool(check, "ModelImplicitConversions", TRUE);
  const a_boolean together = !invoker && edg_tidy_option_bool(check, "SuppressParametersUsedTogether", TRUE);
  TidyParamUse use;
  if (fscope->assoc_block != NULL) use.stmt(fscope->assoc_block);
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    use.init(ci->initializer);
  }
  for (size_t i = 0; i < ps.size();) {
    if (tidy_swap_ignored(ps[i])) { ++i; continue; }
    size_t j = i + 1;
    int worst = 1;
    for (; j < ps.size() && !tidy_swap_ignored(ps[j]); ++j) {
      int found = 0;
      for (size_t k = i; k < j; ++k) {
        const int m = tidy_mix(ps[k]->type, ps[j]->type);
        if (m != 0 && (m != 3 || conversions) &&
            !tidy_alike_names(tidy_name(&ps[k]->source_corresp), tidy_name(&ps[j]->source_corresp)) &&
            !(together && use.used_together(ps[k], ps[j]))) {
          if (m > found) found = m;
        }
      }
      if (found == 0) break;
      if (found > worst) worst = found;
    }
    if (j - i >= (size_t)edg_tidy_option_int("bugprone-easily-swappable-parameters", "MinimumLength", 2)) {
      const char *rn = tidy_name(&rout->source_corresp);
      if (rout->special_kind == sfk_constructor) rn = tidy_name(&parent_class_of(rout)->source_corresp);
      if (invoker) rn = "__invoke";
      std::string msg = std::to_string(j - i) + " adjacent parameters of '" + (rn ? rn : "operator()") + "' of " +
                        (worst == 3 ? "convertible types" : "similar type");
      if (worst == 1) msg += " ('" + tidy_type_str(ps[i]->type, FALSE, NULL) + "')";
      msg += " are easily swapped by mistake";
      /* tier2_checks.cc moves this to where the parameter's declaration starts. */
      tidy_report(&ps[i]->source_corresp.decl_position, "bugprone-easily-swappable-parameters", msg.c_str());
    }
    i = j;
  }
}

static a_boolean tidy_is_class(a_type_ptr t) {
  return t != NULL && (t->kind == tk_class || t->kind == tk_struct);
}

/* modernize-pass-by-value: the one use of `p` copies it into a member or a base. */
static void tidy_check_copied_parameter(a_variable_ptr p, a_type_ptr base, a_scope_ptr fscope) {
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    a_dynamic_init_ptr d = ci->initializer;
    if (ci->compiler_generated || d == NULL || d->kind != dik_constructor) continue;
    an_expr_node_ptr a = d->variant.constructor.args;
    a_routine_ptr used = d->variant.constructor.ptr;
    if (a == NULL || used == NULL || tidy_variable_of(a) != p) continue;
    if (skip_typerefs((a_type_ptr)parent_class_of(used)) == base && (a->next == NULL || a->next->compiler_generated)) {
      tidy_report(&p->source_corresp.decl_position, "modernize-pass-by-value", "pass by value and use std::move");
    }
  }
}

/* Whether an entity is a member of namespace std, at any depth. */
static a_boolean tidy_in_namespace_std(const a_source_correspondence *sc) {
  for (a_scope_ptr scope = sc->parent_scope; scope != NULL; ) {
    if (scope->kind != sck_namespace) return FALSE;
    a_namespace_ptr ns = scope->variant.assoc_namespace;
    if (ns == NULL || ns->source_corresp.name == NULL) return FALSE;
    scope = ns->source_corresp.parent_scope;
    if ((scope == NULL || scope->kind == sck_file) && strcmp(ns->source_corresp.name, "std") == 0) return TRUE;
  }
  return FALSE;
}

/* performance-unnecessary-value-param and modernize-pass-by-value. */
static void tidy_check_value_params(a_routine_ptr rout, a_type_ptr owner, a_scope_ptr fscope,
                                    const TidyMutation &m) {
  for (a_variable_ptr p = fscope->variant.routine.parameters; p != NULL; p = p->next) {
    if (p->is_this_parameter || p->compiler_generated) continue;
    const char *name = tidy_name(&p->source_corresp);
    if (name == NULL || !name[0]) continue;
    a_type_ptr t = skip_typerefs(p->type);
    char msg[512];
    const auto uses = m.uses.find(p);
    if (tidy_is_class(t)) {
      if (rout->special_kind == sfk_constructor && owner != NULL && t != skip_typerefs(owner) && uses != m.uses.end() &&
          uses->second == 1 && !is_trivially_copyable_type(t) && tidy_class_has_move_ctor(t)) {
        tidy_check_copied_parameter(p, t, fscope);
      }
      if (is_trivially_copyable_type(t) || m.mutated.count(p) ||
          tidy_type_allowed("performance-unnecessary-value-param", p->type)) {
        continue;
      }
      /* The one use is a copy: clang-tidy asks to move instead, virtual or not. */
      const auto copy = m.copied.find(p);
      if (copy != m.copied.end() && uses != m.uses.end() && uses->second == 1 &&
          (tidy_class_has_move_ctor(t) || tidy_moves_implicitly(t)) &&
          (f_get_type_qualifiers(p->type, TRUE) & TQ_CONST) == 0 &&
          !(rout->special_kind == sfk_constructor && owner != NULL)) {
        snprintf(msg, sizeof(msg),
                 "parameter '%s' of type %s is passed by value and only copied once; consider moving it to avoid unnecessary copies",
                 name, tidy_quoted_type(p->type).c_str());
        tidy_report(&copy->second->expr_range.start, "performance-unnecessary-value-param", msg, name);
        continue;
      }
      if (rout->is_virtual) continue;
      /* A type that can only be moved has to be passed by value. */
      a_boolean copyable = TRUE;
      a_class_type_supplement_ptr supp = class_type_supp(t);
      for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
        if (e->entity.kind != iek_routine) continue;
        a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
        if (r == NULL || r->special_kind != sfk_constructor || !r->is_deleted) continue;
        a_param_type_ptr fp = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
        a_type_ptr pt = fp ? skip_typerefs(fp->type) : NULL;
        if (pt && pt->kind == tk_pointer && pt->variant.pointer.is_reference &&
            !pt->variant.pointer.is_rvalue_reference && skip_typerefs(pt->variant.pointer.type) == t) {
          copyable = FALSE;
        }
      }
      if (!copyable) continue;
      if ((f_get_type_qualifiers(p->type, TRUE) & TQ_CONST) != 0) {
        snprintf(msg, sizeof(msg),
                 "the const qualified parameter '%s' of type %s is copied for each invocation; consider making it a reference",
                 name, tidy_quoted_type(p->type).c_str());
      } else {
        snprintf(msg, sizeof(msg),
                 "the parameter '%s' of type %s is copied for each invocation but only used as a const reference; consider making it a const reference",
                 name, tidy_quoted_type(p->type).c_str());
      }
      /* A function of namespace std is declared by a system header too:
         changing only this one would declare another, and clang-tidy drops the
         fix. */
      tidy_report(&p->source_corresp.decl_position, "performance-unnecessary-value-param", msg,
                  tidy_in_namespace_std(&rout->source_corresp) ? "std" : NULL);
      continue;
    }
    if (edg_tidy_option_bool("modernize-pass-by-value", "ValuesOnly", FALSE)) continue;
    if (rout->special_kind != sfk_constructor || owner == NULL || t->kind != tk_pointer ||
        !t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference ||
        uses == m.uses.end() || uses->second != 1) {
      continue;
    }
    a_type_ptr ref = t->variant.pointer.type, base = skip_typerefs(ref);
    if ((f_get_type_qualifiers(ref, TRUE) & TQ_CONST) == 0 || !tidy_is_class(base) ||
        base == skip_typerefs(owner) || is_trivially_copyable_type(base) || !tidy_class_has_move_ctor(base)) {
      continue;
    }
    tidy_check_copied_parameter(p, base, fscope);
  }
}

/* performance-unnecessary-copy-initialization: `T copy = returns_const_ref();`
   where the copy is only read. */
/* Whether clang-tidy trusts what this call's returned reference points into to
   outlive the copy: a free or static function without arguments, or a method
   of a variable (not of a member, an element or a temporary) that binds no
   temporary to a parameter. */
static a_boolean tidy_copy_source_is_stable(an_expr_node_ptr call) {
  an_expr_node_ptr f = call->variant.operation.operands;
  a_routine_ptr r = f->variant.routine.ptr;
  a_type_ptr rt = skip_typerefs(r->type);
  an_expr_node_ptr args = f->next;
  const a_boolean method = rt->variant.routine.extra_info->this_class != NULL;
  if (!method) return args == NULL;
  if (args == NULL) return FALSE;
  an_expr_node_ptr object = args;
  args = args->next;
  for (a_param_type_ptr p = rt->variant.routine.extra_info->param_type_list; p != NULL && args != NULL;
       p = p->next, args = args->next) {
    a_type_ptr pt = skip_typerefs(p->type);
    if (pt->kind != tk_pointer || !pt->variant.pointer.is_reference) continue;
    /* What is not an lvalue is a temporary that the result may point into. */
    an_expr_node_ptr a = args;
    while (a != NULL && a->kind == enk_operation &&
           (a->variant.operation.kind == eok_reference_to || tidy_is_conversion(a->variant.operation.kind))) {
      a = a->variant.operation.operands;
    }
    if (a != NULL && (a->kind == enk_temp_init || (a->kind == enk_constant && !a->is_lvalue))) return FALSE;
  }
  for (int depth = 0; object != NULL && depth < 8; ++depth) {
    if (object->kind == enk_variable) {
      /* A reference or a pointer is as good as what it came from: a variable,
         or a member function's result on one. */
      a_variable_ptr v = object->variant.variable.ptr;
      if (v->is_this_parameter) return FALSE;
      if (skip_typerefs(v->type)->kind != tk_pointer || v->is_parameter || v->init_kind == initk_none) return TRUE;
      if (!skip_typerefs(v->type)->variant.pointer.is_reference) return FALSE;
      if (v->init_kind != initk_dynamic || v->initializer.dynamic == NULL ||
          v->initializer.dynamic->kind != dik_expression) {
        return FALSE;
      }
      an_expr_node_ptr init = v->initializer.dynamic->variant.expression;
      while (init != NULL && init->kind == enk_operation && init->variant.operation.operands != NULL &&
             (tidy_is_conversion(init->variant.operation.kind) || init->variant.operation.kind == eok_reference_to ||
              init->variant.operation.kind == eok_address_of || init->variant.operation.kind == eok_ref_indirect)) {
        init = init->variant.operation.operands;
      }
      if (init != NULL && init->kind == enk_operation &&
          (init->variant.operation.kind == eok_dot_member_call ||
           init->variant.operation.kind == eok_points_to_member_call) &&
          init->variant.operation.operands != NULL) {
        object = init->variant.operation.operands->next;
        continue;
      }
      if (init == NULL || init->kind != enk_variable || init == object) return FALSE;
      object = init;
      continue;
    }
    if (object->kind != enk_operation) return FALSE;
    const an_expr_operator_kind op = object->variant.operation.kind;
    if (op != eok_indirect && op != eok_reference_to && op != eok_ref_indirect && op != eok_address_of &&
        !tidy_is_conversion(op)) {
      return FALSE;
    }
    object = object->variant.operation.operands;
  }
  return FALSE;
}

/* A const object is counted as written by the mutation walk, which only asks
   which variables could be made const. */
static a_boolean tidy_written(const TidyMutation &m, a_variable_ptr v) {
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) {
    return m.mutated.count(v) && (f_get_type_qualifiers(t->variant.pointer.type, TRUE) & TQ_CONST) == 0;
  }
  return m.mutated.count(v) && (f_get_type_qualifiers(v->type, TRUE) & TQ_CONST) == 0;
}

static void tidy_check_copies(const TidyMutation &m, a_scope_ptr fscope) {
  std::unique_ptr<TidyMutation> reads; /* made when first wanted */
  std::unordered_set<const void *> reported, locals(m.declared.begin(), m.declared.end());
  for (a_variable_ptr v : m.declared) {
    /* clang-tidy reports one variable of a declaration. */
    a_boolean sibling = FALSE;
    for (auto it = m.earlier.find(v); it != m.earlier.end(); it = m.earlier.find(it->second)) {
      if (reported.count(it->second)) sibling = TRUE;
    }
    if (sibling) continue;
    if (v == NULL || v->compiler_generated || v->is_parameter || v->storage_class == sc_static ||
        v->init_kind != initk_dynamic || v->initializer.dynamic == NULL || tidy_written(m, v) ||
        g_range_vars.count(v)) {
      continue;
    }
    a_type_ptr t = skip_typerefs(v->type);
    if (!tidy_is_class(t) || is_trivially_copyable_type(t)) continue;
    a_dynamic_init_ptr d = v->initializer.dynamic;
    an_expr_node_ptr e = NULL;
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
      e = d->variant.expression;
    } else if (d->kind == dik_constructor && d->variant.constructor.args != NULL) {
      a_routine_ptr ctor = d->variant.constructor.ptr;
      a_param_type_ptr p = ctor ? skip_typerefs(ctor->type)->variant.routine.extra_info->param_type_list : NULL;
      a_type_ptr pt = p ? skip_typerefs(p->type) : NULL;
      if (pt != NULL && pt->kind == tk_pointer && pt->variant.pointer.is_reference &&
          skip_typerefs(pt->variant.pointer.type) == t) {
        e = d->variant.constructor.args;
      }
    }
    while (e != NULL && e->kind == enk_operation && e->variant.operation.operands != NULL &&
           (tidy_is_conversion(e->variant.operation.kind) || e->variant.operation.kind == eok_reference_to ||
            e->variant.operation.kind == eok_ref_indirect)) {
      e = e->variant.operation.operands;
    }
    /* A copy of a local or a parameter that nothing writes. */
    if (e != NULL && e->kind == enk_variable && d->kind == dik_constructor && e->variant.variable.ptr != NULL) {
      a_variable_ptr o = e->variant.variable.ptr;
      a_type_ptr ot = skip_typerefs(o->type);
      const a_boolean ref = ot->kind == tk_pointer && ot->variant.pointer.is_reference;
      if (ref) ot = skip_typerefs(ot->variant.pointer.type);
      if (ot != t || tidy_written(m, o) || o->storage_class == sc_static || o->is_this_parameter ||
          !(o->is_parameter || (!ref && locals.count(o))) ||
          tidy_type_allowed("performance-unnecessary-copy-initialization", v->type)) {
        continue;
      }
      const char *name = tidy_name(&v->source_corresp), *from = tidy_name(&o->source_corresp);
      if (name == NULL || from == NULL) continue;
      std::string msg = std::string("local copy '") + name + "' of the variable '" + from + "' of type " +
                        tidy_quoted_type(v->type) + " is never modified; consider avoiding the copy";
      reported.insert(v);
      tidy_report(&v->source_corresp.decl_position, "performance-unnecessary-copy-initialization", msg.c_str(), name);
      continue;
    }
    if (e == NULL || e->kind != enk_operation || e->variant.operation.operands == NULL || m.mutated.count(v)) continue;
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr f = e->variant.operation.operands;
    if ((op != eok_call && op != eok_dot_member_call && op != eok_points_to_member_call) ||
        f->kind != enk_routine) {
      continue;
    }
    a_type_ptr ret = skip_typerefs(skip_typerefs(f->variant.routine.ptr->type)->variant.routine.return_type);
    if (ret->kind != tk_pointer || !ret->variant.pointer.is_reference || ret->variant.pointer.is_rvalue_reference ||
        !tidy_copy_source_is_stable(e)) {
      continue;
    }
    if (!TidyMutation::const_target(ret)) {
      /* Through the non-const twin of a const method, on a variable that
         nothing writes. */
      if (!TidyMutation::has_const_twin(f->variant.routine.ptr)) continue;
      an_expr_node_ptr o = f->next;
      while (o != NULL && o->kind == enk_operation && o->variant.operation.operands != NULL &&
             (tidy_is_conversion(o->variant.operation.kind) || o->variant.operation.kind == eok_address_of ||
              o->variant.operation.kind == eok_reference_to || o->variant.operation.kind == eok_ref_indirect)) {
        o = o->variant.operation.operands;
      }
      if (o == NULL || o->kind != enk_variable || o->variant.variable.ptr == NULL) continue;
      if (!reads) {
        reads.reset(new TidyMutation);
        reads->const_overloads = TRUE;
        const a_boolean this_was = g_body_mutates_this;
        if (fscope->assoc_block != NULL) reads->stmt(fscope->assoc_block);
        reads->settle();
        g_body_mutates_this = this_was;
      }
      if (reads->mutated.count(o->variant.variable.ptr)) continue;
    }
    const char *name = tidy_name(&v->source_corresp);
    std::string msg;
    if ((f_get_type_qualifiers(v->type, TRUE) & TQ_CONST) != 0) {
      msg = std::string("the const qualified variable '") + name + "' of type " + tidy_quoted_type(v->type) +
            " is copy-constructed from a const reference; consider making it a const reference";
    } else {
      msg = std::string("the variable '") + name + "' of type " + tidy_quoted_type(v->type) +
            " is copy-constructed from a const reference but is only used as const reference; consider making it a const reference";
    }
    if (tidy_type_allowed("performance-unnecessary-copy-initialization", v->type)) continue;
    reported.insert(v);
    tidy_report(&v->source_corresp.decl_position, "performance-unnecessary-copy-initialization", msg.c_str(), name);
  }
}

/* The type as clang-tidy spells it in misc-const-correctness. */
static std::string tidy_const_type_text(a_variable_ptr v, a_type_ptr u) {
  std::string type_text;
  if (tidy_is_lambda_class(u)) {
    a_line_number l = 0;
    a_const_char *file = NULL, *full = NULL;
    a_boolean at_end = FALSE;
    if (u->source_corresp.decl_position.seq != 0) {
      (void)conv_seq_to_file_and_line(u->source_corresp.decl_position.seq, &file, &full, &l, &at_end);
    }
    char *real = full != NULL ? realpath(full, NULL) : NULL;
    char buf[4200];
    snprintf(buf, sizeof(buf), "'(lambda at %s:%lu:%u)'", real ? real : (full ? full : "?"), (unsigned long)l,
             g_columns.byte_col((uint32_t)l, (uint32_t)u->source_corresp.decl_position.column));
    free(real);
    type_text = buf;
    a_type_ptr r = skip_typerefs(v->type);
    if (r->kind == tk_pointer && (r->variant.pointer.is_reference || r->variant.pointer.is_rvalue_reference)) {
      type_text.insert(type_text.size() - 1, r->variant.pointer.is_reference ? " &" : " &&");
    }
  } else {
    type_text = tidy_quoted_type(v->type);
    a_type_ptr e = u;
    while (e->kind == tk_array) e = skip_typerefs(e->variant.array.element_type);
    const size_t q = type_text.find('?');
    a_line_number l = 0;
    if (q != std::string::npos && tidy_is_class(e) && tidy_name(&e->source_corresp) == NULL &&
        e->source_corresp.decl_position.seq != 0) {
      a_const_char *file = NULL, *full = NULL;
      a_boolean at_end = FALSE;
      (void)conv_seq_to_file_and_line(e->source_corresp.decl_position.seq, &file, &full, &l, &at_end);
      char *real = full != NULL ? realpath(full, NULL) : NULL;
      char buf[4200];
      snprintf(buf, sizeof(buf), "%s (unnamed at %s:%lu:%u)",
               e->kind == tk_union ? "union" : e->kind == tk_class ? "class" : "struct",
               real ? real : (full ? full : "?"), (unsigned long)l,
               g_columns.byte_col((uint32_t)l, (uint32_t)e->source_corresp.decl_position.column));
      free(real);
      type_text.replace(q, 1, buf);
    }
  }
  return type_text;
}

/* The names a type has through using-declarations, `std::int64_t` for
   ::int64_t.  clang-tidy does not report a variable declared with one, so
   tier2_checks.cc looks for them in the declaration. */
static void tidy_collect_usings(a_scope_ptr scope, const std::string &prefix,
                                std::unordered_map<const void *, std::string> &out) {
  if (scope == NULL) return;
  for (a_using_decl_ptr ud = scope->using_declarations; ud != NULL; ud = ud->next) {
    if (ud->is_using_directive || ud->is_class_member || ud->entity.kind != iek_type || ud->entity.ptr == NULL ||
        prefix.empty()) {
      continue;
    }
    const char *name = tidy_name(&((a_type_ptr)ud->entity.ptr)->source_corresp);
    if (name != NULL && name[0]) out[ud->entity.ptr] += prefix + name + ",";
  }
  for (a_namespace_ptr n = scope->namespaces; n != NULL; n = n->next) {
    if (n->is_namespace_alias) continue;
    const char *name = tidy_name(&n->source_corresp);
    if (name != NULL && name[0]) tidy_collect_usings(n->variant.assoc_scope, prefix + name + "::", out);
  }
}

static std::string tidy_using_names(a_type_ptr t) {
  static std::unordered_map<const void *, std::string> names;
  static const void *of = NULL;
  if (of != il_header.primary_scope) {
    of = il_header.primary_scope;
    names.clear();
    tidy_collect_usings(il_header.primary_scope, "", names);
  }
  while (t != NULL && tidy_name(&t->source_corresp) == NULL) {
    if (t->kind == tk_typeref) {
      t = t->variant.typeref.type;
    } else if (t->kind == tk_pointer) {
      t = t->variant.pointer.type;
    } else {
      return "";
    }
  }
  auto it = t == NULL ? names.end() : names.find(t);
  return it == names.end() ? std::string() : "\x01" + it->second;
}

/* misc-const-correctness: the variable's own value, or a reference's target. */
static void tidy_check_const_value(a_variable_ptr v, const TidyMutation &m) {
  if (m.mutated.count(v)) return;
  const char *name = tidy_name(&v->source_corresp);
  a_type_ptr t = skip_typerefs(v->type), u = t;
  a_boolean pointer_value = FALSE;
  if (t->kind == tk_pointer) {
    /* Only references: pointers are not asked to be const themselves. */
    if (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference) {
      u = skip_typerefs(t->variant.pointer.type);
      if (u->kind == tk_pointer || TidyMutation::const_target(t)) return;
    } else {
      /* The pointer itself, when asked for. */
      if (!edg_tidy_option_bool("misc-const-correctness", "WarnPointersAsValues", FALSE) ||
          (f_get_type_qualifiers(v->type, FALSE) & TQ_CONST) != 0 ||
          (v->init_kind == initk_none && !v->is_parameter)) {
        return;
      }
      pointer_value = TRUE;
    }
  } else {
    if ((f_get_type_qualifiers(v->type, FALSE) & TQ_CONST) != 0) return;
    while (u->kind == tk_array) {
      if ((f_get_type_qualifiers(u->variant.array.element_type, FALSE) & TQ_CONST) != 0) break;
      u = skip_typerefs(u->variant.array.element_type);
    }
    if (u->kind == tk_array ||
        (u->kind == tk_pointer && !edg_tidy_option_bool("misc-const-correctness", "WarnPointersAsValues", FALSE))) {
      return;
    }
    /* Left uninitialized (a class without a constructor to run). */
    if (v->init_kind == initk_none && !v->is_parameter && !m.initialized.count(v) && u->kind != tk_class &&
        u->kind != tk_struct) {
      return;
    }
  }
  if (u->kind == tk_template_param) {
    a_lambda_ptr l = tidy_lambda_of(v);
    if (l != NULL && l->closure_class != NULL) u = l->closure_class;
  }
  if (u->kind == tk_template_param || u->kind == tk_unknown || u->kind == tk_error) return;
  if (v->is_parameter && u->kind == tk_array) return; /* spelled `T (&)[n]` */
  if (tidy_type_allowed("misc-const-correctness", u) ||
      (tidy_is_lambda_class(u) && !edg_tidy_option_bool("misc-const-correctness", "AnalyzeLambdas", TRUE))) {
    return;
  }
  if (!edg_tidy_option_bool("misc-const-correctness",
                            t->kind == tk_pointer && !pointer_value ? "AnalyzeReferences" : "AnalyzeValues", TRUE) ||
      (v->declared_with_auto_type_specifier &&
       !edg_tidy_option_bool("misc-const-correctness", "AnalyzeAutoVariables", TRUE))) {
    return;
  }
  const std::string msg = std::string("variable '") + name + "' of type " + tidy_const_type_text(v, u) +
                          " can be declared 'const'" + tidy_using_names(v->type);
  /* tier2_checks.cc moves this to the start of the declaration. */
  tidy_report(&v->source_corresp.decl_position, "misc-const-correctness", msg.c_str(), name);
}

/* ... and what a pointer points at. */
static void tidy_check_const_pointee(a_variable_ptr v, const TidyMutation &m) {
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind != tk_pointer || t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference ||
      TidyMutation::const_target(t) || m.pointee.count(v) || (!v->is_parameter && v->init_kind == initk_none) ||
      !edg_tidy_option_bool("misc-const-correctness", "AnalyzePointers", TRUE) ||
      !edg_tidy_option_bool("misc-const-correctness", "WarnPointersAsPointers", TRUE)) {
    return;
  }
  /* clang-tidy wants a written `*`: a typedef of a pointer is left alone. */
  for (a_type_ptr s = v->type; s != NULL && s->kind == tk_typeref; s = s->variant.typeref.type) {
    if (tidy_name(&s->source_corresp) != NULL) return;
  }
  a_type_ptr u = skip_typerefs(t->variant.pointer.type);
  if (u->kind == tk_routine || u->kind == tk_template_param || u->kind == tk_unknown || u->kind == tk_error) return;
  if (tidy_type_allowed("misc-const-correctness", u)) return;
  const char *name = tidy_name(&v->source_corresp);
  std::string type_text = tidy_quoted_type(v->type);
  if ((f_get_type_qualifiers(v->type, TRUE) & TQ_RESTRICT) != 0 && type_text.find("__restrict") == std::string::npos) {
    type_text.insert(type_text.find('\'', 1), " __restrict");
  }
  const std::string msg = std::string("pointee of variable '") + name + "' of type " + type_text +
                          " can be declared 'const'" + tidy_using_names(v->type);
  tidy_report(&v->source_corresp.decl_position, "misc-const-correctness", msg.c_str(), name);
}

/* clang-tidy looks at one variable of a declaration: the first that has an
   initializer there, which a class object always has. */
static a_boolean tidy_follows_initialized(a_variable_ptr v, const TidyMutation &m) {
  for (auto it = m.earlier.find(v); it != m.earlier.end(); it = m.earlier.find(it->second)) {
    a_variable_ptr e = it->second;
    a_type_ptr t = skip_typerefs(e->type);
    while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
    if (e->init_kind != initk_none || m.initialized.count(e) || tidy_is_class(t)) return TRUE;
  }
  return FALSE;
}

static void tidy_check_const_locals(const TidyMutation &m) {
  for (a_variable_ptr v : m.declared) {
    if (v == NULL || v->compiler_generated || v->is_parameter || v->is_this_parameter || v->is_constexpr) continue;
    if (v->storage_class == sc_extern || v->is_struct_binding || v->is_struct_binding_container ||
        (v->storage_class == sc_static && (m.unread_lambda || v->init_kind == initk_none))) {
      continue;
    }
    const char *name = tidy_name(&v->source_corresp);
    if (name == NULL || !name[0] || tidy_follows_initialized(v, m)) continue;
    tidy_check_const_value(v, m);
    tidy_check_const_pointee(v, m);
  }
}

/* Parameters: only a free function's, as clang-tidy does. */
static void tidy_check_const_params(a_routine_ptr rout, a_scope_ptr fscope, const TidyMutation &m) {
  if (rout->source_corresp.is_class_member || rout->is_template_function ||
      !edg_tidy_option_bool("misc-const-correctness", "AnalyzeParameters", TRUE)) {
    return;
  }
  for (a_variable_ptr p = fscope->variant.routine.parameters; p != NULL; p = p->next) {
    if (p->compiler_generated || p->is_this_parameter) continue;
    const char *name = tidy_name(&p->source_corresp);
    if (name == NULL || !name[0]) continue;
    a_type_ptr t = skip_typerefs(p->type);
    if (t->kind != tk_pointer || t->variant.pointer.is_rvalue_reference) continue;
    if (t->variant.pointer.is_reference) {
      tidy_check_const_value(p, m);
    } else {
      tidy_check_const_value(p, m); /* only with WarnPointersAsValues */
      tidy_check_const_pointee(p, m);
    }
  }
}

/* The analyses that need a function's body as a whole. */
static void tidy_check_body(a_routine_ptr rout, a_type_ptr owner, a_scope_ptr fscope) {
  TidyMutation m;
  a_type_ptr ft = skip_typerefs(rout->type);
  if (ft->kind == tk_routine) {
    a_type_ptr rt = skip_typerefs(ft->variant.routine.return_type);
    m.by_value = !(rt->kind == tk_pointer && (rt->variant.pointer.is_reference || rt->variant.pointer.is_rvalue_reference));
  }
  if (fscope->assoc_block != NULL) m.stmt(fscope->assoc_block);
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    m.dinit(ci->initializer);
  }
  /* With NRVO the return statements do not name the local they return. */
  if (a_variable_ptr rv = fscope->variant.routine.return_value_variable) {
    a_type_ptr rt = skip_typerefs(rv->type);
    if (tidy_is_class(rt) && (tidy_class_has_move_ctor(rt) || tidy_moves_implicitly(rt))) m.mutated.insert(rv);
  }
  m.settle();
  for (const void *v : m.pointee) {
    if (static_cast<const a_variable *>(v)->is_this_parameter) g_body_mutates_this = TRUE;
  }
  if (g_graph != NULL && !rout->is_template_function) {
    if (g_graph->find(rout) == g_graph->end()) g_graph_order->push_back(rout);
    (*g_graph)[rout] = m.callees;
  }
  tidy_check_const_locals(m);
  tidy_check_const_params(rout, fscope, m);
  tidy_check_copies(m, fscope);
  tidy_check_value_params(rout, owner, fscope, m);
  if (!(rout->source_corresp.is_class_member && tidy_is_lambda_class((a_type_ptr)parent_class_of(rout)))) {
    tidy_check_swappable(rout, fscope);
  }
}

/* misc-no-recursion: every function on a cycle of the call graph (Tarjan). */
struct TidyCycles {
  std::unordered_map<const void *, int> index, low;
  std::vector<a_routine_ptr> stack;
  std::unordered_set<const void *> on_stack;
  int next = 0;

  void report(a_routine_ptr r) {
    const char *n = r->source_corresp.is_class_member && tidy_is_lambda_class((a_type_ptr)parent_class_of(r))
                        ? "operator()" : tidy_name(&r->source_corresp);
    char msg[512];
    snprintf(msg, sizeof(msg), "function '%s' is within a recursive call chain", n ? n : "operator");
    a_source_position *pos = &r->source_corresp.decl_position;
    if (r->source_corresp.is_class_member && tidy_is_lambda_class((a_type_ptr)parent_class_of(r))) {
      pos = &((a_type_ptr)parent_class_of(r))->source_corresp.decl_position;
    }
    tidy_report(pos, "misc-no-recursion", msg);
  }

  void visit(a_routine_ptr r) {
    index[r] = low[r] = ++next;
    stack.push_back(r);
    on_stack.insert(r);
    bool self = false;
    for (a_routine_ptr c : (*g_graph)[r]) {
      if (c == r) self = true;
      if (g_graph->find(c) == g_graph->end()) continue;
      if (!index.count(c)) {
        visit(c);
        low[r] = std::min(low[r], low[c]);
      } else if (on_stack.count(c)) {
        low[r] = std::min(low[r], index[c]);
      }
    }
    if (low[r] != index[r]) return;
    std::vector<a_routine_ptr> comp;
    for (;;) {
      a_routine_ptr x = stack.back();
      stack.pop_back();
      on_stack.erase(x);
      comp.push_back(x);
      if (x == r) break;
    }
    if (comp.size() > 1 || self) {
      for (a_routine_ptr x : comp) report(x);
    }
  }
};

/* The call graph goes on through template instantiations, `run<lambda>` or
   std::any_of's predicate, whose bodies no other check reads. */
static void tidy_add_instantiations() {
  for (size_t i = 0; i < g_graph_order->size(); ++i) {
    const std::vector<a_routine_ptr> callees = (*g_graph)[(*g_graph_order)[i]];
    for (a_routine_ptr c : callees) {
      if (c->is_prototype_instantiation || c->function_def_number == NULL_function_def_number ||
          g_graph->find(c) != g_graph->end()) {
        continue;
      }
      a_scope_ptr fscope = scope_for_routine_or_null(c);
      if (fscope == NULL) continue;
      TidyMutation m;
      if (fscope->assoc_block != NULL) m.stmt(fscope->assoc_block);
      for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
        m.dinit(ci->initializer);
      }
      (*g_graph)[c] = m.callees;
      g_graph_order->push_back(c);
    }
  }
}

static void tidy_report_recursion() {
  tidy_add_instantiations();
  TidyCycles t;
  for (a_routine_ptr r : *g_graph_order) {
    if (!t.index.count(r)) t.visit(r);
  }
}

static a_boolean tidy_has_mutable_member(a_type_ptr t) {
  t = skip_typerefs(t);
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (f->is_mutable) return TRUE;
    /* clang's hasMutableFields() counts those of a member's class too. */
    a_type_ptr ft = skip_typerefs(f->type);
    while (ft->kind == tk_array) ft = skip_typerefs(ft->variant.array.element_type);
    if ((ft->kind == tk_class || ft->kind == tk_struct || ft->kind == tk_union) && tidy_has_mutable_member(ft)) {
      return TRUE;
    }
  }
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (tidy_has_mutable_member(bc->type)) return TRUE;
  }
  return FALSE;
}

/* Where the class body declares `r`, or NULL when that is in a header: a
   member of a header's class that is defined here is defined out of line. */
static a_source_position *tidy_in_class_position(a_routine_ptr r, a_type_ptr owner) {
  a_line_number line = 0;
  if (!tidy_in_primary(&skip_typerefs(owner)->source_corresp.decl_position, &line)) return NULL;
  return &r->source_corresp.decl_position;
}

static void tidy_check_nodiscard(a_routine_ptr rout, a_type_ptr owner) {
  if (owner == NULL || rout->special_kind != sfk_none || rout->has_nodiscard_attribute || rout->is_deleted ||
      rout->is_template_function || !rout->source_corresp.is_class_member) {
    return;
  }
  a_type_ptr type = skip_typerefs(rout->type);
  a_routine_type_supplement_ptr extra = type->variant.routine.extra_info;
  if (extra->this_class == NULL || (extra->qualifiers & TQ_CONST) == 0 || extra->has_ellipsis) return;
  a_type_ptr ret = skip_typerefs(type->variant.routine.return_type);
  if (ret->kind == tk_void || ret->kind == tk_template_param) return;
  if (tidy_is_lambda_class(owner)) return;
  for (a_param_type_ptr p = extra->param_type_list; p != NULL; p = p->next) {
    a_type_ptr pt = skip_typerefs(p->type);
    if (pt->kind == tk_template_param) return;
    if (pt->kind != tk_pointer) continue;
    if (!pt->variant.pointer.is_reference && !pt->variant.pointer.is_rvalue_reference) return;
    if (!TidyMutation::const_target(pt)) return;
  }
  if (tidy_has_mutable_member(owner)) return;
  const char *name = tidy_name(&rout->source_corresp);
  if (name == NULL || !name[0]) return;
  char msg[512];
  const char *written = edg_tidy_option("modernize-use-nodiscard", "ReplacementString");
  snprintf(msg, sizeof(msg), "function '%s' should be marked %s", name,
           written != NULL ? written : "[[nodiscard]]");
  /* tier2_checks.cc moves this to the start of the declaration. */
  tidy_report(&rout->source_corresp.decl_position, "modernize-use-nodiscard", msg, name);
}

static bool tidy_parts_may_throw(a_type_ptr t, int depth);

/* Whether destroying a `t` may throw. */
static bool tidy_destructor_may_throw(a_type_ptr t, int depth) {
  t = skip_typerefs(t);
  while (t != NULL && t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct) || depth > 8) return false;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->special_kind != sfk_destructor) continue;
    a_type_ptr f = skip_typerefs(r->type);
    an_exception_specification_ptr spec = f->variant.routine.extra_info->exception_specification;
    if (spec != NULL && !spec->compiler_generated) return spec->throw_any;
  }
  return tidy_parts_may_throw(t, depth + 1);
}

static bool tidy_parts_may_throw(a_type_ptr t, int depth) {
  t = skip_typerefs(t);
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct)) return false;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (tidy_destructor_may_throw(f->type, depth)) return true;
  }
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (a_base_class_ptr b = supp ? supp->base_classes : NULL; b != NULL; b = b->next) {
    if (b->direct && tidy_destructor_may_throw(b->type, depth)) return true;
  }
  return false;
}

/* The later declarations in the file's source sequence, by the entity declared.
   The member declarations of classes are among them. */
static void tidy_secondary_positions(a_source_sequence_entry_ptr e,
                                     std::unordered_map<const void *, a_source_position> &out, int depth) {
  for (; e != NULL && depth < 8; e = e->next) {
    if (e->entity.kind == iek_src_seq_secondary_decl) {
      a_src_seq_secondary_decl_ptr d = (a_src_seq_secondary_decl_ptr)e->entity.ptr;
      out.emplace(d->entity.ptr, d->decl_position);
    } else if (e->entity.kind == iek_src_seq_sublist) {
      tidy_secondary_positions(((a_src_seq_sublist_ptr)e->entity.ptr)->source_sequence_list, out, depth + 1);
    }
  }
}

/* `path<TAB>line<TAB>name` for the in-class declaration of `r` when a header has
   it, where a fix of the definition has to follow it; else empty. */
static std::string tidy_declaration_elsewhere(a_routine_ptr r, const char *name) {
  static std::unordered_map<const void *, a_source_position> later;
  static a_boolean read = FALSE;
  if (!read) {
    read = TRUE;
    tidy_secondary_positions(il_header.primary_scope->source_sequence_list, later, 0);
  }
  const auto found = later.find(r);
  if (name == NULL || found == later.end() || found->second.seq == 0) return std::string();
  a_const_char *file_name = NULL, *full_name = NULL;
  a_line_number line = 0;
  a_boolean at_end = FALSE;
  a_source_file_ptr sfp = conv_seq_to_file_and_line(found->second.seq, &file_name, &full_name, &line, &at_end);
  if (sfp == NULL || sfp == il_header.primary_source_file || sfp->full_name == NULL) return std::string();
  return std::string(sfp->full_name) + "\t" + std::to_string((unsigned long)line) + "\t" + name;
}

/* modernize-use-override on a member at `line`:`col`. */
static void tidy_check_override(a_routine_ptr rout, uint32_t line, uint32_t col) {
  if (!rout->is_virtual || !rout->overrides_base_member || rout->override || rout->final ||
      (rout->special_kind == sfk_destructor &&
       edg_tidy_option_bool("modernize-use-override", "IgnoreDestructors", FALSE))) {
    return;
  }
  const char *over = edg_tidy_option("modernize-use-override", "OverrideSpelling");
  const char *fin = edg_tidy_option("modernize-use-override", "FinalSpelling");
  const std::string said = std::string("annotate this function with '") + (over ? over : "override") +
                           "' or (rarely) '" + (fin ? fin : "final") + "'";
  push_sem_diag(EDG_SEM_USE_OVERRIDE, "modernize-use-override", line, col, said.c_str(),
                tidy_name(&rout->source_corresp));
}

/* A class template's instantiation may override what its pattern cannot say it
   does (the base is a parameter); clang-tidy reports that unless told not to. */
static void tidy_instantiated_overrides(a_type_ptr type) {
  if (edg_tidy_option_bool("modernize-use-override", "IgnoreTemplateInstantiations", FALSE)) return;
  a_class_type_supplement_ptr supp = class_type_supp(type);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    a_line_number line = 0;
    if (r == NULL || r->compiler_generated || !tidy_in_primary(&r->source_corresp.decl_position, &line)) continue;
    tidy_check_override(r, (uint32_t)line, (uint32_t)r->source_corresp.decl_position.column);
  }
}

/* misc-const-correctness again over the instantiations: a call that is
   dependent in the definition is resolved there, and clang-tidy reports what
   either shows. */
static void tidy_const_instances() {
  for (a_routine_ptr r : g_instances) {
    a_line_number line = 0;
    if (!tidy_in_primary(&r->source_corresp.decl_position, &line)) continue;
    a_scope_ptr f = r->defined && r->function_def_number != NULL_function_def_number
                        ? scope_for_routine_or_null(r) : NULL;
    if (f == NULL) continue;
    const a_boolean this_was = g_body_mutates_this;
    TidyMutation m;
    if (f->assoc_block != NULL) m.stmt(f->assoc_block);
    for (a_constructor_init_ptr ci = f->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
      m.dinit(ci->initializer);
    }
    m.settle();
    g_body_mutates_this = this_was;
    ++g_in_instance;
    tidy_check_const_locals(m);
    --g_in_instance;
  }
}

static void tidy_check_routine(a_routine_ptr rout, a_type_ptr owner) {
  for (const SemExtension &e : sem_extensions()) {
    if (e.routine != NULL && rout != NULL) e.routine(rout, owner);
  }
  if (rout == NULL || rout->compiler_generated) return;
  if (g_visited->count(rout)) return;
  g_visited->insert(rout);

  /* Skip non-prototype template instantiations to avoid duplicate diagnostics. */
  if (rout->is_template_function && !rout->is_specialized && !rout->is_prototype_instantiation) {
    g_instances.push_back(rout);
    return;
  }

  a_line_number line = 0;
  if (!tidy_in_primary(&rout->source_corresp.decl_position, &line)) return;
  uint32_t col = (uint32_t)rout->source_corresp.decl_position.column;

  a_type_ptr fn_type = skip_typerefs(rout->type);
  if (fn_type == NULL || fn_type->kind != tk_routine) return;
  a_routine_type_supplement_ptr extra = fn_type->variant.routine.extra_info;

  if (owner == NULL && extra != NULL && extra->this_class != NULL) {
    owner = extra->this_class;
  }

  const char *rname = tidy_name(&rout->source_corresp);

  if ((rout->special_kind == sfk_none || rout->special_kind == sfk_operator) &&
      !rout->compiler_generated && fn_type->variant.routine.return_type != NULL &&
      skip_typerefs(fn_type->variant.routine.return_type)->kind != tk_void) {
    /* tier2_checks.cc drops it where `auto` is already written. */
    tidy_report(&rout->source_corresp.decl_position, "modernize-use-trailing-return-type",
                "use a trailing return type for this function");
  }

  /* The checks on a declaration go where the class body has it, which for an
     out-of-line definition may be a header. */
  a_source_position *declared = owner != NULL ? tidy_in_class_position(rout, owner)
                                              : &rout->source_corresp.decl_position;
  const a_line_number defined_line = line;
  const uint32_t defined_col = col;
  a_line_number declared_line = 0;
  const a_boolean declared_here = declared != NULL && tidy_in_primary(declared, &declared_line);
  if (declared_here) {
  line = declared_line;
  col = (uint32_t)declared->column;

  /* 1. modernize-use-override */
  tidy_check_override(rout, (uint32_t)line, col);
  /* Keywords that say again what another says: tier2_checks.cc sees whether
     `virtual` is written. */
  if (rout->is_virtual && (rout->override || rout->final) &&
      !(rout->special_kind == sfk_destructor &&
        edg_tidy_option_bool("modernize-use-override", "IgnoreDestructors", FALSE))) {
    const std::string flags = std::string("redundant ") + (rout->override ? "o" : "-") + (rout->final ? "f" : "-");
    push_sem_diag(EDG_SEM_USE_OVERRIDE, "modernize-use-override", (uint32_t)line, col, flags.c_str(), rname);
  }

  /* 2. google-explicit-constructor */
  if (rout->special_kind == sfk_constructor &&
      !rout->is_explicit_constructor &&
      !rout->is_deleted &&
      !rout->is_initializer_list_ctor &&
      extra != NULL) {
    int total_params = 0;
    int required_params = 0;
    a_param_type_ptr first_param = extra->param_type_list;
    for (a_param_type_ptr p = first_param; p != NULL; p = p->next) {
      total_params++;
      if (!p->has_default_arg) required_params++;
    }
    if (total_params >= 1 && required_params <= 1 && first_param != NULL) {
      /* Check if copy or move constructor: first parameter is reference to owner class. */
      bool is_copy_or_move = false;
      a_type_ptr pt = skip_typerefs(first_param->type);
      if (pt != NULL && pt->kind == tk_pointer &&
          (pt->variant.pointer.is_reference || pt->variant.pointer.is_rvalue_reference)) {
        a_type_ptr target = skip_typerefs(pt->variant.pointer.type);
        if (target == owner) {
          is_copy_or_move = true;
        }
      }
      if (!is_copy_or_move) {
        push_sem_diag(EDG_SEM_EXPLICIT_CTOR, "google-explicit-constructor",
                      (uint32_t)line, col,
                      "single-argument constructors must be marked explicit to avoid unintentional implicit conversions",
                      rname);
      }
    }
  } else if (rout->special_kind == sfk_conversion &&
             !rout->is_explicit_conversion_function &&
             !rout->is_deleted) {
    push_sem_diag(EDG_SEM_EXPLICIT_CTOR, "google-explicit-constructor",
                  (uint32_t)line, col,
                  "conversion operator must be marked explicit to avoid unintentional implicit conversions",
                  rname);
  }

  /* 3. readability-const-return-type */
  if (rout->special_kind != sfk_constructor &&
      rout->special_kind != sfk_destructor) {
    a_type_ptr ret = fn_type->variant.routine.return_type;
    if (ret != NULL) {
      a_type_ptr ret_base = skip_typerefs(ret);
      bool is_ref = (ret_base->kind == tk_pointer &&
                     (ret_base->variant.pointer.is_reference ||
                      ret_base->variant.pointer.is_rvalue_reference));
      if (ret_base->kind != tk_void && !is_ref && rout->defined) {
        a_type_qualifier_set q = f_get_type_qualifiers(ret, /*top_level=*/TRUE);
        if ((q & TQ_CONST) != 0) {
          const std::string msg = "return type " + tidy_quoted_type(ret) +
              " is 'const'-qualified at the top level, which may reduce code readability without improving const correctness";
          push_sem_diag(EDG_SEM_CONST_RETURN_TYPE, "readability-const-return-type",
                        (uint32_t)line, col, msg.c_str(), rname);
        }
      }
    }
  }

  /* 3b. Wave 4 declaration-level semantic checks */
  /* performance-noexcept-move-constructor */
  if (owner != NULL && !rout->is_deleted && !rout->is_defaulted && extra != NULL &&
      (rout->special_kind == sfk_constructor ||
       (rout->special_kind == sfk_operator && rout->variant.opname_kind == onk_assign))) {
    a_param_type_ptr fp = extra->param_type_list;
    if (fp != NULL && (fp->next == NULL || fp->next->has_default_arg)) {
      a_type_ptr pt = skip_typerefs(fp->type);
      if (pt && pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference &&
          skip_typerefs(pt->variant.pointer.type) == owner) {
        an_exception_specification_ptr esp = extra->exception_specification;
        if (esp == NULL || esp->compiler_generated) {
          push_sem_diag(EDG_SEM_NOEXCEPT_MOVE_CTOR, "performance-noexcept-move-constructor",
                        (uint32_t)line, col,
                        rout->special_kind == sfk_constructor
                            ? "move constructors should be marked noexcept"
                            : "move assignment operators should be marked noexcept",
                        rname);
        }
      }
    }
  }

  /* performance-noexcept-destructor: nothing written, and a base or member
     destructor may throw. An explicit noexcept(false) is meant. */
  if (rout->special_kind == sfk_destructor && !rout->is_deleted && owner != NULL && extra != NULL &&
      (extra->exception_specification == NULL || extra->exception_specification->compiler_generated) &&
      tidy_parts_may_throw(owner, 0)) {
    push_sem_diag(EDG_SEM_NOEXCEPT_DTOR, "performance-noexcept-destructor",
                  (uint32_t)line, col,
                  "destructors should be marked noexcept", rname);
  }

  /* performance-noexcept-swap */
  if (rname && strcmp(rname, "swap") == 0 && !rout->is_deleted && extra != NULL && tidy_is_swap(rout, owner)) {
    an_exception_specification_ptr esp = extra->exception_specification;
    if (esp == NULL || esp->compiler_generated) {
      push_sem_diag(EDG_SEM_NOEXCEPT_SWAP, "performance-noexcept-swap",
                    (uint32_t)line, col,
                    "swap functions should be marked noexcept", rname);
    }
  }

  /* misc-unconventional-assign-operator */
  if (owner != NULL && rout->special_kind == sfk_operator &&
      rout->variant.opname_kind == onk_assign && !rout->is_deleted && !rout->compiler_generated &&
      !rout->is_defaulted) {
    const char *cls = tidy_name(&skip_typerefs(owner)->source_corresp);
    const std::string name = cls != NULL ? cls : "T";
    const auto say = [&](const std::string &msg) {
      push_sem_diag(EDG_SEM_UNCONVENTIONAL_ASSIGN, "misc-unconventional-assign-operator", (uint32_t)line, col,
                    msg.c_str(), rname);
    };
    a_type_ptr ret = fn_type->variant.routine.return_type;
    a_type_ptr ret_base = ret ? skip_typerefs(ret) : NULL;
    if (ret_base == NULL || ret_base->kind != tk_pointer || !ret_base->variant.pointer.is_reference ||
        ret_base->variant.pointer.is_rvalue_reference ||
        skip_typerefs(ret_base->variant.pointer.type) != owner ||
        (f_get_type_qualifiers(ret_base->variant.pointer.type, TRUE) & TQ_CONST) != 0) {
      say("operator=() should return '" + name + "&'");
    }
    a_param_type_ptr fp = extra != NULL ? extra->param_type_list : NULL;
    a_type_ptr pt = fp != NULL ? skip_typerefs(fp->type) : NULL;
    if (pt != NULL) {
      const bool rvalue = pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference;
      const bool reference = !rvalue && pt->kind == tk_pointer && pt->variant.pointer.is_reference;
      a_type_ptr to = reference || rvalue ? pt->variant.pointer.type : fp->type;
      if (skip_typerefs(to) == skip_typerefs(owner) && (reference || rvalue)) {
        const bool is_const = (f_get_type_qualifiers(to, TRUE) & TQ_CONST) != 0;
        if (reference != is_const) say("operator=() should take '" + name + " const&', '" + name + "&&' or '" + name + "'");
      }
    }
    if (((extra->this_qualifiers | extra->qualifiers) & TQ_CONST) != 0) say("operator=() should not be marked 'const'");
    if (rout->is_virtual) say("operator=() should not be marked 'virtual'");
  }

  /* google-default-arguments: default arguments on virtual methods */
  if (rout->is_virtual && extra != NULL) {
    for (a_param_type_ptr p = extra->param_type_list; p != NULL; p = p->next) {
      if (p->has_default_arg) {
        push_sem_diag(EDG_SEM_DEFAULT_ARGS_VIRTUAL, "google-default-arguments",
                      (uint32_t)line, col,
                      "default arguments on virtual or override methods are prohibited",
                      rname);
        break;
      }
    }
  }

  tidy_check_nodiscard(rout, owner);
  }
  line = defined_line;
  col = defined_col;

  /* 4 & 5 & 6+: Checks on function definitions (parameters, body, this usage, = default) */
  if (rout->defined &&
      rout->function_def_number != NULL_function_def_number &&
      !rout->is_defaulted && !rout->is_deleted) {
    a_scope_ptr fscope = scope_for_routine_or_null(rout);
    if (fscope != NULL) {
      for (a_variable_ptr param = fscope->variant.routine.parameters;
           param != NULL; param = param->next) {
        if (param->is_this_parameter) continue;
        if (param->compiler_generated) continue;
        a_line_number pline = 0;
        if (!tidy_in_primary(&param->source_corresp.decl_position, &pline)) continue;
        uint32_t pcol = (uint32_t)param->source_corresp.decl_position.column;
        const char *pname = tidy_name(&param->source_corresp);
        tidy_check_length(&param->source_corresp, "parameter");

        /* 4. misc-unused-parameters */
        /* Not an override's or a stub's: clang's non-strict default. */
        const a_boolean strict = edg_tidy_option_bool("misc-unused-parameters", "StrictMode", FALSE);
        const a_boolean stub =
            (rout->is_virtual && (!strict || edg_tidy_option_bool("misc-unused-parameters", "IgnoreVirtual", FALSE))) ||
            (!strict && is_empty_block_body(fscope->assoc_block) &&
             (rout->special_kind != sfk_constructor || fscope->variant.routine.constructor_inits == NULL));
        if (!stub && pname != NULL && pname[0] != '\0' &&
            !param->source_corresp.maybe_unused &&
            !param->used &&
            !param->source_corresp.referenced &&
            !param->address_taken) {
          char msg[512];
          snprintf(msg, sizeof(msg), "parameter '%s' is unused", pname);
          push_sem_diag(EDG_SEM_UNUSED_PARAM, "misc-unused-parameters",
                        (uint32_t)pline, pcol, msg, pname);
        }

      }

      /* modernize-use-equals-default: empty default ctor or dtor */
      if ((rout->special_kind == sfk_destructor ||
           (rout->special_kind == sfk_constructor &&
            extra != NULL && extra->param_type_list == NULL &&
            fscope->variant.routine.constructor_inits == NULL)) &&
          is_empty_block_body(fscope->assoc_block)) {
        push_sem_diag(EDG_SEM_USE_EQUALS_DEFAULT, "modernize-use-equals-default",
                      (uint32_t)line, col,
                      rout->special_kind == sfk_destructor ? "use '= default' to define a trivial destructor"
                                                             : "use '= default' to define a trivial default constructor",
                      rname);
      }

      tidy_check_wave6_ctor(rout, owner, fscope, (uint32_t)line, col);

      /* Walk statements & expressions first so g_body_uses_this / g_body_mutates_this are exact */
      g_body_uses_this = FALSE;
      g_body_mutates_this = FALSE;
      g_curr_owner_class = owner;
      g_curr_routine = rout;
      std::vector<a_variable_ptr> local_vars;
      g_local_vars = &local_vars;
      for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
        if (!ci->compiler_generated && !ci->use_field_initializer) tidy_check_dynamic_init(ci->initializer);
      }
      if (fscope->assoc_block != NULL) {
        tidy_check_stmt(fscope->assoc_block);
      }
      g_local_vars = NULL;
      g_curr_owner_class = NULL;
      g_curr_routine = NULL;

      /* Check local variables collected from stmk_decl statements */
      tidy_check_local_var_list(local_vars);
      tidy_check_body(rout, owner, fscope);
      tidy_check_local_types(fscope);

      /* readability-convert-member-functions-to-static / make-member-function-const */
      /* Not for a class template's instantiation, which clang-tidy leaves. */
      a_boolean is_nonstatic_member = (owner != NULL && extra != NULL && extra->this_class != NULL &&
                                       !rout->is_template_function);
      if (is_nonstatic_member && !g_body_uses_this &&
          !rout->is_virtual &&
          rout->special_kind == sfk_none && rname && rname[0] &&
          !is_empty_block_body(fscope->assoc_block)) {
        char msg[512];
        snprintf(msg, sizeof(msg), "method '%s' can be made static", rname);
        const std::string elsewhere = tidy_declaration_elsewhere(rout, rname);
        push_sem_diag(EDG_SEM_CONVERT_TO_STATIC,
                      "readability-convert-member-functions-to-static",
                      (uint32_t)line, col, msg, elsewhere.empty() ? rname : elsewhere.c_str());
      } else if (is_nonstatic_member && g_body_uses_this && !g_body_mutates_this &&
                 !rout->is_virtual &&
                 rout->special_kind == sfk_none && rname && rname[0] &&
                 (extra->qualifiers & TQ_CONST) == 0 &&
                 !is_empty_block_body(fscope->assoc_block)) {
        /* readability-make-member-function-const */
        char msg[512];
        snprintf(msg, sizeof(msg), "method '%s' can be made const", rname);
        const std::string elsewhere = tidy_declaration_elsewhere(rout, rname);
        push_sem_diag(EDG_SEM_MAKE_MEMBER_CONST,
                      "readability-make-member-function-const",
                      (uint32_t)line, col, msg, elsewhere.empty() ? rname : elsewhere.c_str());
      }
    }
  }
}

/* Gathers into `found` the `_t` name of the operands of `e` that are of type
   `t` as written.  False when they do not share one: clang then has no common
   sugar to keep. */
static bool tidy_same_arithmetic(a_type_ptr a, a_type_ptr b) {
  a = skip_typerefs(a), b = skip_typerefs(b);
  /* `long` has more than one node. */
  return a == b || (a->kind == tk_integer && b->kind == tk_integer && !a->variant.integer.enum_type &&
                    !b->variant.integer.enum_type && !a->variant.integer.bool_type && !b->variant.integer.bool_type &&
                    !a->variant.integer.wchar_t_type && !b->variant.integer.wchar_t_type &&
                    a->variant.integer.int_kind == b->variant.integer.int_kind);
}

static bool tidy_shared_sugar(an_expr_node_ptr e, a_type_ptr t, int depth, a_type_ptr *found) {
  e = e != NULL ? tidy_as_written(e) : NULL;
  /* A converted operand does not count. */
  if (e == NULL || e->type == NULL || depth > 6 || !tidy_same_arithmetic(e->type, t)) return true;
  /* The front end gives a conditional its first operand's name. */
  const bool conditional = e->kind == enk_operation && e->variant.operation.kind == eok_question;
  for (a_type_ptr named = e->type; !conditional && named->kind == tk_typeref; named = named->variant.typeref.type) {
    const char *name = tidy_name(&named->source_corresp);
    const size_t n = name != NULL ? strlen(name) : 0;
    if (n > 2 && strcmp(name + n - 2, "_t") == 0) {
      if (*found != NULL && strcmp(tidy_name(&(*found)->source_corresp), name) != 0) return false;
      *found = named;
      return true;
    }
  }
  /* A literal with no suffix is an `int`, converted to any other type. */
  a_line_number line = 0;
  if (e->kind == enk_constant && e->expr_range.start.seq != 0 && tidy_in_primary(&e->expr_range.start, &line) &&
      line > 0 && line <= g_line_starts.size()) {
    size_t i = g_line_starts[line - 1] + g_columns.byte_col(line, (uint32_t)e->expr_range.start.column) - 1;
    if (i >= g_text.size() || !isdigit((unsigned char)g_text[i])) return false;
    for (; i < g_text.size() && isalnum((unsigned char)g_text[i]); ++i) {
      if (strchr("uUlL", g_text[i]) != NULL) return false;
    }
    const a_type_ptr base = skip_typerefs(t);
    return base->kind == tk_integer && base->variant.integer.int_kind != ik_int;
  }
  if (e->kind != enk_operation) return false;
  const an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr o = e->variant.operation.operands;
  /* A shift has its left operand's type. */
  if (k == eok_shiftl || k == eok_shiftr) return tidy_shared_sugar(o, t, depth + 1, found);
  if (k == eok_question && o != NULL) o = o->next;
  else if (k != eok_add && k != eok_subtract && k != eok_multiply && k != eok_divide && k != eok_remainder &&
           k != eok_and && k != eok_or && k != eok_xor && k != eok_parens) {
    return false;
  }
  for (; o != NULL; o = o->next) {
    if (!tidy_shared_sugar(o, t, depth + 1, found)) return false;
  }
  return true;
}

static a_type_ptr tidy_operand_sugar(an_expr_node_ptr e, a_type_ptr t, int depth) {
  a_type_ptr found = NULL;
  return tidy_shared_sugar(e, t, depth, &found) ? found : NULL;
}

static an_expr_node_ptr tidy_first_returned(a_statement_ptr s, int depth) {
  for (; s != NULL && depth < 12; s = s->next) {
    an_expr_node_ptr found = NULL;
    switch (s->kind) {
      case stmk_return:
        return s->expr;
      case stmk_block:
        found = tidy_first_returned(s->variant.block.statements, depth + 1);
        break;
      case stmk_if:
        found = tidy_first_returned(s->variant.if_stmt.then_statement, depth + 1);
        if (found == NULL) found = tidy_first_returned(s->variant.if_stmt.else_statement, depth + 1);
        break;
      case stmk_for:
        found = tidy_first_returned(s->variant.for_loop.statement, depth + 1);
        break;
      case stmk_range_based_for:
        found = tidy_first_returned(s->variant.range_based_for_loop.statement, depth + 1);
        break;
      case stmk_while:
      case stmk_end_test_while:
        found = tidy_first_returned(s->variant.loop_statement, depth + 1);
        break;
      default:
        break;
    }
    if (found != NULL) return found;
  }
  return NULL;
}

/* A lambda's body gets the same checks as a function's. */
/* The call operator of a lambda with `auto` parameters, or of one that is used
   as a function pointer. */
static void tidy_check_lambda_swappable(a_type_ptr closure, a_boolean invoker) {
  a_class_type_supplement_ptr supp = class_type_supp(closure);
  if (supp == NULL || supp->assoc_scope == NULL) return;
  for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->special_kind != sfk_operator || r->variant.opname_kind != onk_function_call ||
        r->function_def_number == NULL_function_def_number ||
        (!invoker && !r->is_prototype_instantiation)) continue;
    a_line_number line = 0;
    if (!tidy_in_primary(&r->source_corresp.decl_position, &line)) continue;
    a_scope_ptr fscope = scope_for_routine_or_null(r);
    if (fscope != NULL) tidy_check_swappable(r, fscope, invoker);
  }
}

/* The return type of a generic lambda, which only its prototype has: `auto`
   unless it does not depend on the parameters. */
static void tidy_generic_lambda_return(a_type_ptr closure) {
  /* all_except_auto leaves a generic lambda's deduced type alone. */
  const char *lambdas = edg_tidy_option("modernize-use-trailing-return-type", "TransformLambdas");
  if (lambdas != NULL && strcmp(lambdas, "all_except_auto") == 0) return;
  a_class_type_supplement_ptr supp = class_type_supp(closure);
  if (supp == NULL || supp->assoc_scope == NULL) return;
  for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->special_kind != sfk_operator || r->variant.opname_kind != onk_function_call ||
        !r->is_prototype_instantiation) continue;
    tidy_report(&closure->source_corresp.decl_position, "modernize-use-trailing-return-type",
                "use a trailing return type for this lambda", "auto");
    return;
  }
}

static void tidy_check_lambda(a_type_ptr closure) {
  a_class_type_supplement_ptr supp = class_type_supp(closure);
  if (g_visited->count(closure)) return;
  g_visited->insert(closure);
  a_line_number line = 0;
  if (!tidy_in_primary(&closure->source_corresp.decl_position, &line)) return;
  a_routine_ptr r = NULL;
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr m = (a_routine_ptr)e->entity.ptr;
    if (m != NULL && m->special_kind == sfk_operator && m->variant.opname_kind == onk_function_call) r = m;
  }
  if (r == NULL || r->function_def_number == NULL_function_def_number) {
    tidy_generic_lambda_return(closure);
    return;
  }
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope == NULL) return;
  /* tier2_checks.cc drops it where a return type is written. */
  /* The type the fix writes, where it has a name. */
  a_type_ptr rt = skip_typerefs(r->type)->variant.routine.return_type;
  a_boolean sugared = FALSE;
  std::string written = rt != NULL ? tidy_type_str(rt, FALSE, &sugared) : std::string();
  /* Deduction loses the `_t` name the returned value was declared with. */
  if (rt != NULL && skip_typerefs(rt)->kind == tk_integer && fscope->assoc_block != NULL) {
    an_expr_node_ptr value = tidy_first_returned(fscope->assoc_block, 0);
    a_type_ptr found = NULL;
    if (!tidy_shared_sugar(value, rt, 0, &found)) {
      /* Operands that differ leave the type itself, where one gave its name. */
      value = tidy_as_written(value);
      if (value->kind == enk_operation && value->variant.operation.kind == eok_question) {
        written = tidy_type_str(rt, TRUE, NULL);
      }
    } else if (found != NULL && rt->kind == tk_integer) {
      written = tidy_type_str(found, FALSE, NULL);
    }
  }
  /* A container's member typedef means nothing outside the container. */
  for (const char *member : {"value_type", "mapped_type", "key_type", "element_type", "reference", "const_reference"}) {
    if (written.find(member) != std::string::npos) written = tidy_type_str(rt, TRUE, NULL);
  }
  /* A generic lambda's deduced type waits for the instantiation. */
  if (r->is_template_function && (rt == NULL || is_template_dependent_type(rt))) written = "auto";
  if (rt != NULL && skip_typerefs(rt)->kind == tk_nullptr) written = "std::nullptr_t";
  /* clang writes a type of an unnamed namespace without it. */
  for (size_t at; (at = written.find("(anonymous namespace)::")) != std::string::npos;) written.erase(at, 23);
  const bool nameable = !written.empty() && written.find_first_of("?(") == std::string::npos &&
                        written.find("lambda") == std::string::npos && written.find("unnamed") == std::string::npos &&
                        written.find("anonymous") == std::string::npos;
  /* all_except_auto leaves alone a lambda whose type waits for instantiation:
     a generic one, or one inside a template. */
  const char *lambdas = edg_tidy_option("modernize-use-trailing-return-type", "TransformLambdas");
  if (lambdas == NULL || strcmp(lambdas, "all_except_auto") != 0 ||
      !(r->is_template_function || closure->variant.class_struct_union.is_prototype_instantiation ||
        closure->variant.class_struct_union.is_nonreal_class)) {
    tidy_report(&closure->source_corresp.decl_position, "modernize-use-trailing-return-type",
                "use a trailing return type for this lambda", nameable ? written.c_str() : NULL);
  }
  for (a_variable_ptr p = fscope->variant.routine.parameters; p != NULL; p = p->next) {
    const char *name = tidy_name(&p->source_corresp);
    if (p->is_this_parameter || p->compiler_generated || name == NULL || !name[0]) continue;
    tidy_check_length(&p->source_corresp, "parameter");
    if (!p->source_corresp.maybe_unused && !p->used && !p->source_corresp.referenced && !p->address_taken) {
      char msg[512];
      snprintf(msg, sizeof(msg), "parameter '%s' is unused", name);
      tidy_report(&p->source_corresp.decl_position, "misc-unused-parameters", msg, name);
    }
  }
  tidy_check_swappable(r, fscope);
  std::vector<a_variable_ptr> local_vars;
  g_local_vars = &local_vars;
  g_curr_routine = r;
  g_curr_owner_class = NULL;
  if (fscope->assoc_block != NULL) tidy_check_stmt(fscope->assoc_block);
  g_local_vars = NULL;
  g_curr_routine = NULL;
  tidy_check_local_var_list(local_vars);
  tidy_check_body(r, NULL, fscope);
  tidy_check_local_types(fscope);
}

static const char *tidy_int_kind_name(an_integer_kind k) {
  switch (k) {
    case ik_short: return "short";
    case ik_unsigned_short: return "unsigned short";
    case ik_unsigned_int: return "unsigned int";
    case ik_long: return "long";
    case ik_unsigned_long: return "unsigned long";
    case ik_long_long: return "long long";
    case ik_unsigned_long_long: return "unsigned long long";
    default: return "int";
  }
}

static void tidy_check_enum(a_type_ptr type) {
  if (type == NULL || type->kind != tk_integer || !type->variant.integer.enum_type) return;
  if (g_visited->count(type)) return;
  g_visited->insert(type);

  a_line_number line = 0;
  if (!tidy_in_primary(&type->source_corresp.decl_position, &line)) return;
  uint32_t col = (uint32_t)type->source_corresp.decl_position.column;
  const char *ename = tidy_name(&type->source_corresp);

  a_host_large_integer low = 0, high = 0;
  if (tidy_enum_constants(type) == NULL) return;
  for (a_constant_ptr c = tidy_enum_constants(type); c != NULL; c = c->next) {
    if (c->kind != ck_integer) return;
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(&c->variant.integer_value,
                                             int_kind_is_signed[(int)c->type->variant.integer.int_kind], &v, &err);
    if (err) return;
    if (v < low) low = v;
    if (v > high) high = v;
  }
  const unsigned needed = low >= 0 ? (high <= 255 ? 1 : high <= 65535 ? 2 : 4)
                          : (low >= -128 && high <= 127 ? 1 : low >= -32768 && high <= 32767 ? 2 : 4);
  if (needed >= type->size) return;
  /* clang gives an unfixed enum without negative values an unsigned base. */
  const char *base = !type->variant.integer.has_explicit_enum_base && !type->variant.integer.is_scoped_enum &&
                             low >= 0
                         ? "unsigned int"
                         : tidy_int_kind_name(type->variant.integer.int_kind);
  std::string shown = ename != NULL && ename[0] ? ename : "";
  if (shown.empty()) {
    a_const_char *file = NULL, *full = NULL;
    a_boolean at_end = FALSE;
    a_line_number l = 0;
    (void)conv_seq_to_file_and_line(type->source_corresp.decl_position.seq, &file, &full, &l, &at_end);
    char *real = full != NULL ? realpath(full, NULL) : NULL;
    char buf[4200];
    snprintf(buf, sizeof(buf), "(unnamed enum at %s:%lu:%u)", real ? real : "?", (unsigned long)l,
             g_columns.byte_col((uint32_t)l, col));
    free(real);
    shown = buf;
  }
  const char *small = low >= 0 ? (needed == 1 ? "uint8_t" : "uint16_t") : (needed == 1 ? "int8_t" : "int16_t");
  char msg[4500];
  snprintf(msg, sizeof(msg),
           "enum '%s' uses a larger base type ('%s', size: %lu bytes) than necessary for its value set, consider using 'std::%s' (%u byte%s) as the base type to reduce its size",
           shown.c_str(), base, (unsigned long)type->size, small, needed, needed == 1 ? "" : "s");
  const std::vector<std::string> ignored = tidy_option_items("performance-enum-size", "EnumIgnoreList", "");
  if (!ignored.empty()) {
    if (tidy_matches_any(ignored, tidy_qualified_name(&type->source_corresp))) return;
  }
  /* clang-tidy leaves what is inside `extern "C" { }` to C. */
  for (a_source_sequence_entry_ptr e = il_header.primary_scope->source_sequence_list; e != NULL; e = e->next) {
    if (e->entity.kind != iek_linkage_spec_block) continue;
    const a_linkage_spec_block *b = (const a_linkage_spec_block *)e->entity.ptr;
    if (b->name_linkage != nlk_cplusplus_external && type->source_corresp.decl_position.seq >= b->position.seq &&
        type->source_corresp.decl_position.seq <= b->end_position.seq) {
      return;
    }
  }
  tidy_report(&type->source_corresp.decl_position, "performance-enum-size", msg);
}

static a_boolean tidy_all_members_public(a_class_type_supplement_ptr supp) {
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_field) continue;
    const a_field_ptr f = (a_field_ptr)e->entity.ptr;
    if (f != NULL && !f->compiler_generated && f->source_corresp.access != as_public) return FALSE;
  }
  return TRUE;
}

/* Whether the copy constructor (or, `assign`, the copy assignment) the
   compiler declares for `type` is deleted: what a base or member cannot be
   copied by, and for assignment a reference or `const` member. */
static a_boolean tidy_implicit_copy_deleted(a_type_ptr type, a_boolean assign, int depth = 0);

static a_boolean tidy_copy_unavailable(a_type_ptr t, a_boolean assign, int depth) {
  t = skip_typerefs(t);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if ((t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union) || depth > 16) return FALSE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  a_boolean declared = FALSE, move = FALSE;
  for (an_il_entity_list_entry_ptr e = supp != NULL ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->compiler_generated) continue;
    if (assign ? r->special_kind != sfk_operator || r->variant.opname_kind != onk_assign
               : r->special_kind != sfk_constructor) {
      continue;
    }
    a_type_ptr rt = skip_typerefs(r->type);
    a_param_type_ptr p = rt->kind == tk_routine && rt->variant.routine.extra_info != NULL
                             ? rt->variant.routine.extra_info->param_type_list : NULL;
    if (p == NULL || (p->next != NULL && !p->next->has_default_arg)) continue;
    a_type_ptr pt = skip_typerefs(p->type);
    if (pt->kind != tk_pointer || skip_typerefs(pt->variant.pointer.type) != t) continue;
    if (pt->variant.pointer.is_rvalue_reference) move = TRUE;
    else if (pt->variant.pointer.is_reference) {
      declared = TRUE;
      if (r->is_deleted || r->source_corresp.access == as_private) return TRUE;
    }
  }
  if (declared) return FALSE;
  return move || tidy_implicit_copy_deleted(t, assign, depth + 1);
}

static a_boolean tidy_implicit_copy_deleted(a_type_ptr type, a_boolean assign, int depth) {
  a_class_type_supplement_ptr supp = class_type_supp(type);
  for (a_base_class_ptr b = supp != NULL ? supp->base_classes : NULL; b != NULL; b = b->next) {
    if (b->direct && tidy_copy_unavailable(b->type, assign, depth)) return TRUE;
  }
  for (a_field_ptr f = type->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    const a_boolean reference = ft->kind == tk_pointer && (ft->variant.pointer.is_reference ||
                                                           ft->variant.pointer.is_rvalue_reference);
    if (assign && (reference || (f_get_type_qualifiers(f->type, TRUE) & TQ_CONST) != 0)) return TRUE;
    if (!assign && reference && ft->variant.pointer.is_rvalue_reference) return TRUE;
    if (!reference && tidy_copy_unavailable(f->type, assign, depth)) return TRUE;
  }
  return FALSE;
}

static void tidy_check_type(a_type_ptr type) {
  for (const SemExtension &e : sem_extensions()) {
    if (e.type != NULL && type != NULL) e.type(type);
  }
  if (type == NULL) return;
  if (type->kind == tk_integer && type->variant.integer.enum_type) {
    tidy_check_enum(type);
    return;
  }
  if (type->kind != tk_class && type->kind != tk_struct && type->kind != tk_union) return;
  if (type->kind != tk_union && tidy_is_lambda_class(type)) {
    tidy_check_lambda(type);
    return;
  }
  if (type->variant.class_struct_union.is_template_class &&
      !type->variant.class_struct_union.is_prototype_instantiation) {
    tidy_instantiated_overrides(type);
    return;
  }
  if (g_visited->count(type)) return;
  g_visited->insert(type);
  if (!type->variant.class_struct_union.is_template_class) tidy_check_wave7_class(type);

  a_line_number line = 0;
  if (!tidy_in_primary(&type->source_corresp.decl_position, &line)) {
    /* A header's class: its members may still be defined in this file. */
    a_class_type_supplement_ptr hs = class_type_supp(type);
    for (an_il_entity_list_entry_ptr e = hs ? hs->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind == iek_routine) tidy_check_routine((a_routine_ptr)e->entity.ptr, type);
      else if (e->entity.kind == iek_type) tidy_check_type((a_type_ptr)e->entity.ptr);
    }
    return;
  }
  uint32_t col = (uint32_t)type->source_corresp.decl_position.column;
  const char *cname = tidy_name(&type->source_corresp);

  a_class_type_supplement_ptr supp = class_type_supp(type);
  if (supp == NULL) return;

  a_boolean has_virtual = FALSE;
  a_boolean has_virtual_dtor = FALSE;
  a_boolean dtor_is_protected = FALSE;
  a_boolean user_dtor = FALSE, user_copy_ctor = FALSE, user_copy_assign = FALSE;
  a_boolean user_move_ctor = FALSE, user_move_assign = FALSE;
  a_boolean dtor_is_defaulted = FALSE, copy_is_deleted = TRUE;

  /* A member template's body is only in its prototype, which is not listed
     with the members. */
  for (a_template_ptr tp = supp->assoc_scope != NULL ? supp->assoc_scope->templates : NULL; tp != NULL;
       tp = tp->next) {
    if (tp->kind == templk_function || tp->kind == templk_member_function) {
      a_routine_ptr r = tp->prototype_instantiation.routine;
      if (r != NULL && r->defined) tidy_check_routine(r, type);
    }
  }

  a_boolean has_method = FALSE;
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r && !r->compiler_generated && !tidy_is_static_member(r)) has_method = TRUE;
  }

  for (an_il_entity_list_entry_ptr entry = supp->member_declarations;
       entry != NULL; entry = entry->next) {
    switch (entry->entity.kind) {
      case iek_routine: {
        a_routine_ptr r = (a_routine_ptr)entry->entity.ptr;
        if (r && !r->compiler_generated) {
          if (r->is_virtual) has_virtual = TRUE;
          if (r->special_kind == sfk_destructor) {
            user_dtor = TRUE;
            dtor_is_defaulted = r->is_defaulted;
            if (r->is_virtual) has_virtual_dtor = TRUE;
            if (r->source_corresp.access == as_protected ||
                r->source_corresp.access == as_private) {
              dtor_is_protected = TRUE;
            }
          } else if (r->special_kind == sfk_constructor ||
                     (r->special_kind == sfk_operator &&
                      r->variant.opname_kind == onk_assign)) {
            a_type_ptr rft = skip_typerefs(r->type);
            a_param_type_ptr fp = (rft && rft->kind == tk_routine && rft->variant.routine.extra_info)
                                      ? rft->variant.routine.extra_info->param_type_list
                                      : NULL;
            if (fp != NULL && (fp->next == NULL || fp->next->has_default_arg)) {
              a_type_ptr pt = skip_typerefs(fp->type);
              if (pt && pt->kind == tk_pointer &&
                  (pt->variant.pointer.is_reference || pt->variant.pointer.is_rvalue_reference)) {
                a_type_ptr tgt = skip_typerefs(pt->variant.pointer.type);
                if (tgt == type) {
                  if (r->special_kind == sfk_constructor) {
                    if (pt->variant.pointer.is_rvalue_reference) user_move_ctor = TRUE;
                    else user_copy_ctor = TRUE, copy_is_deleted &= r->is_deleted;
                  } else {
                    if (pt->variant.pointer.is_rvalue_reference) user_move_assign = TRUE;
                    else user_copy_assign = TRUE, copy_is_deleted &= r->is_deleted;
                  }
                  /* modernize-use-equals-delete: private unimplemented copy ctor / assign */
                  if (r->source_corresp.access == as_private &&
                      !r->defined && !r->is_deleted && !r->is_defaulted) {
                    a_line_number dline = 0;
                    if (tidy_in_primary(&r->source_corresp.decl_position, &dline)) {
                      push_sem_diag(EDG_SEM_USE_EQUALS_DELETE, "modernize-use-equals-delete",
                                    (uint32_t)dline,
                                    (uint32_t)r->source_corresp.decl_position.column,
                                    "use '= delete' to prohibit calling of a special member function",
                                    tidy_name(&r->source_corresp));
                    }
                  }
                }
              }
            }
          }
        }
        tidy_check_routine(r, type);
        break;
      }
      case iek_field: {
        a_field_ptr f = (a_field_ptr)entry->entity.ptr;
        a_line_number mline = 0;
        if (f && !f->compiler_generated &&
            tidy_in_primary(&f->source_corresp.decl_position, &mline)) {
          a_type_ptr ft = skip_typerefs(f->type);
          const a_boolean is_ref = ft && ft->kind == tk_pointer &&
                                   (ft->variant.pointer.is_reference ||
                                    ft->variant.pointer.is_rvalue_reference);
          if (is_ref || (f_get_type_qualifiers(f->type, TRUE) & TQ_CONST) != 0) {
            const char *fname = tidy_name(&f->source_corresp);
            char msg[512];
            snprintf(msg, sizeof(msg), "member '%s' %s", fname ? fname : "<unnamed>",
                     is_ref ? "is a reference" : "is const qualified");
            push_sem_diag(EDG_SEM_CONST_OR_REF_MEMBER,
                          "cppcoreguidelines-avoid-const-or-ref-data-members",
                          (uint32_t)mline, (uint32_t)f->source_corresp.decl_position.column,
                          msg, fname);
          }
        }
        if (has_method && type->kind != tk_union && f && !f->compiler_generated &&
            f->source_corresp.access != as_private) {
          a_line_number fline = 0;
          if (tidy_in_primary(&f->source_corresp.decl_position, &fline)) {
            const char *fname = tidy_name(&f->source_corresp);
            char msg[512];
            snprintf(msg, sizeof(msg), "member variable '%s' has %s visibility", fname ? fname : "<unnamed>",
                     f->source_corresp.access == as_public ? "public" : "protected");
            const char *names[2] = {"misc-non-private-member-variables-in-classes",
                                    "cppcoreguidelines-non-private-member-variables-in-classes"};
            a_boolean reports[2];
            for (int which = 0; which < 2; ++which) {
              reports[which] =
                  !(f->source_corresp.access == as_public &&
                    edg_tidy_option_exact(names[which], "IgnorePublicMemberVariables", FALSE)) &&
                  !(edg_tidy_option_exact(names[which], "IgnoreClassesWithAllMemberVariablesBeingPublic", which) &&
                    tidy_all_members_public(supp));
            }
            if (reports[0] || reports[1]) {
              push_sem_diag(EDG_SEM_NON_PRIVATE_MEMBER_VARS,
                            tidy_split_name(names[0], reports[0], names[1], reports[1]), (uint32_t)fline,
                            (uint32_t)f->source_corresp.decl_position.column, msg, fname);
            }
          }
        }
        break;
      }
      case iek_type:
        tidy_check_type((a_type_ptr)entry->entity.ptr);
        break;
      default:
        break;
    }
  }

  /* cppcoreguidelines-virtual-class-destructor */
  if (has_virtual && !has_virtual_dtor && !dtor_is_protected && !tidy_base_has_virtual_dtor(type) &&
      !type->variant.class_struct_union.final) {
    char msg[512];
    snprintf(msg, sizeof(msg),
             "destructor of '%s' is public and non-virtual",
             cname ? cname : "<anonymous>");
    push_sem_diag(EDG_SEM_VIRTUAL_CLASS_DTOR,
                  "cppcoreguidelines-virtual-class-destructor",
                  (uint32_t)line, col, msg, cname);
  }

  /* cppcoreguidelines-special-member-functions (Rule of 3 / 5) */
  int special_count = (user_dtor ? 1 : 0) + (user_copy_ctor ? 1 : 0) +
                      (user_copy_assign ? 1 : 0) + (user_move_ctor ? 1 : 0) +
                      (user_move_assign ? 1 : 0);
  const char *smf = "cppcoreguidelines-special-member-functions";
  const a_boolean rule_of_3 = user_dtor && user_copy_ctor && user_copy_assign;
  const a_boolean no_moves = !user_move_ctor && !user_move_assign;
  const a_boolean allowed =
      (special_count == 1 && user_dtor && dtor_is_defaulted &&
       edg_tidy_option_bool(smf, "AllowSoleDefaultDtor", FALSE)) ||
      (rule_of_3 && no_moves && edg_tidy_option_bool(smf, "AllowMissingMoveFunctions", FALSE)) ||
      (rule_of_3 && no_moves && copy_is_deleted &&
       edg_tidy_option_bool(smf, "AllowMissingMoveFunctionsWhenCopyIsDeleted", FALSE));
  /* A copy the compiler deletes need not be declared, nor then a move that was
     not declared either. */
  a_boolean no_copy_wanted = FALSE, no_move_wanted = FALSE;
  if (!user_copy_ctor && !user_copy_assign &&
      edg_tidy_option_bool(smf, "AllowImplicitlyDeletedCopyOrMove", FALSE) &&
      (user_move_ctor || user_move_assign ||
       (tidy_implicit_copy_deleted(type, FALSE) && tidy_implicit_copy_deleted(type, TRUE)))) {
    no_copy_wanted = TRUE;
    no_move_wanted = no_moves;
  }
  const int unwanted = (no_copy_wanted ? 2 : 0) + (no_move_wanted ? 2 : 0);
  if (special_count > 0 && special_count < 5 - unwanted && !allowed) {
    const char *dtor = "a destructor";
    for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
      if (r->special_kind == sfk_destructor && !r->compiler_generated && !r->is_deleted) {
        dtor = r->is_defaulted ? "a default destructor" : r->defined ? "a non-default destructor" : "a destructor";
      }
    }
    const struct { a_boolean have; const char *is; const char *isnt; } all[] = {
        {user_dtor, dtor, "a destructor"},
        {user_copy_ctor, "a copy constructor", "a copy constructor"},
        {user_copy_assign, "a copy assignment operator", "a copy assignment operator"},
        {user_move_ctor, "a move constructor", "a move constructor"},
        {user_move_assign, "a move assignment operator", "a move assignment operator"}};
    std::vector<const char *> have, lack;
    for (size_t i = 0; i < 5; ++i) {
      if (!all[i].have && ((no_copy_wanted && (i == 1 || i == 2)) || (no_move_wanted && i >= 3))) continue;
      (all[i].have ? have : lack).push_back(all[i].have ? all[i].is : all[i].isnt);
    }
    auto join = [](const std::vector<const char *> &v, const char *last) {
      std::string out;
      for (size_t i = 0; i < v.size(); ++i) {
        if (i != 0) out += i + 1 == v.size() ? last : ", ";
        out += v[i];
      }
      return out;
    };
    const std::string msg = std::string("class '") + (cname ? cname : "<anonymous>") + "' defines " +
                            join(have, " and ") + " but does not define " + join(lack, " or ");
    push_sem_diag(EDG_SEM_SPECIAL_MEMBER_FUNCTIONS, "cppcoreguidelines-special-member-functions",
                  (uint32_t)line, col, msg.c_str(), cname);
  }
}

/* Lambdas and local classes live in the scopes of a function body. */
static void tidy_check_local_types(a_scope_ptr scope) {
  if (scope == NULL) return;
  const a_routine_ptr routine = g_curr_routine;
  for (a_type_ptr type = scope->types; type != NULL; type = type->next) tidy_check_type(type);
  g_curr_routine = routine;
  for (a_scope_ptr inner = scope->scopes; inner != NULL; inner = inner->next) tidy_check_local_types(inner);
}

static void tidy_check_scope(a_scope_ptr scope) {
  for (const SemExtension &e : sem_extensions()) {
    if (e.scope != NULL && scope != NULL) e.scope(scope);
  }
  if (scope == NULL) return;
  /* misc-unused-using-decls */
  for (a_using_decl_ptr ud = scope->using_declarations; ud != NULL; ud = ud->next) {
    if (ud->is_using_directive || ud->is_class_member) continue;
    a_line_number uline = 0;
    if (!tidy_in_primary(&ud->position, &uline)) continue;
    a_source_correspondence *sc = NULL;
    a_boolean is_unused = FALSE;
    if (ud->entity.kind == iek_routine && ud->entity.ptr) {
      sc = &((a_routine_ptr)ud->entity.ptr)->source_corresp;
      is_unused = !sc->referenced;
    } else if (ud->entity.kind == iek_variable && ud->entity.ptr) {
      a_variable_ptr uv = (a_variable_ptr)ud->entity.ptr;
      sc = &uv->source_corresp;
      is_unused = !uv->used && !uv->address_taken;
    } else if (ud->entity.kind == iek_type && ud->entity.ptr) {
      sc = &((a_type_ptr)ud->entity.ptr)->source_corresp;
      is_unused = !sc->referenced;
    }
    if (sc != NULL && is_unused) {
      const char *uname = tidy_name(sc);
      char msg[512];
      snprintf(msg, sizeof(msg), "using decl '%s' is unused", uname ? uname : "<entity>");
      push_sem_diag(EDG_SEM_UNUSED_USING_DECLS, "misc-unused-using-decls",
                    (uint32_t)uline, (uint32_t)ud->position.column, msg, uname);
    }
  }
  /* cppcoreguidelines-avoid-non-const-global-variables */
  if (scope->kind == sck_file || scope->kind == sck_namespace) {
    for (a_variable_ptr gv = scope->variables; gv != NULL; gv = gv->next) {
      a_line_number l = 0;
      if (gv->init_kind == initk_dynamic && !gv->compiler_generated &&
          tidy_in_primary(&gv->source_corresp.decl_position, &l)) {
        tidy_check_dynamic_init(gv->initializer.dynamic);
      }
      tidy_check_static_object(gv);
    }
    for (a_variable_ptr gv = scope->variables; gv != NULL; gv = gv->next) {
      if (gv->compiler_generated || gv->type == NULL) continue;
      if (gv->source_corresp.name_linkage == (a_name_linkage_kind)nlk_internal &&
          edg_tidy_option_bool("cppcoreguidelines-avoid-non-const-global-variables", "AllowInternalLinkage", FALSE)) {
        continue;
      }
      a_line_number gline = 0;
      if (!tidy_in_primary(&gv->source_corresp.decl_position, &gline)) continue;
      const char *gname = tidy_name(&gv->source_corresp);
      if (gname == NULL) gname = "<unnamed>";
      auto report = [&](const std::string &msg) {
        push_sem_diag(EDG_SEM_NON_CONST_GLOBAL, "cppcoreguidelines-avoid-non-const-global-variables",
                      (uint32_t)gline, (uint32_t)gv->source_corresp.decl_position.column, msg.c_str(), gname);
      };
      a_type_ptr plain = skip_typerefs(gv->type);
      const a_boolean pointer = plain->kind == tk_pointer;
      const a_boolean reference =
          pointer && (plain->variant.pointer.is_reference || plain->variant.pointer.is_rvalue_reference);
      /* An array is as const as its elements. */
      a_type_ptr gt = gv->type;
      while (skip_typerefs(gt)->kind == tk_array) gt = skip_typerefs(gt)->variant.array.element_type;
      if (!reference && (f_get_type_qualifiers(gt, /*top_level=*/TRUE) & TQ_CONST) == 0) {
        report(std::string("variable '") + gname + "' is non-const and globally accessible, consider making it const");
      }
      if (pointer) {
        a_type_ptr to = plain->variant.pointer.type;
        if ((f_get_type_qualifiers(to, /*top_level=*/TRUE) & TQ_CONST) == 0) {
          report(std::string("variable '") + gname + "' provides global access to a non-const object; consider making the " +
                 (reference ? "referenced" : "pointed-to") + " data 'const'");
        }
      }
    }
  }
  for (a_namespace_ptr ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias) continue;
    /* A namespace's position is its first opening, usually in a header, so it
       says nothing about the members; each of those is filtered by its own
       position. The standard library has none in the primary file. */
    const char *name = tidy_name(&ns->source_corresp);
    if (scope->kind == sck_file && name != NULL &&
        strcmp(name, "__gnu_cxx") == 0) {
      continue;
    }
    if (ns->variant.assoc_scope != NULL) tidy_check_scope(ns->variant.assoc_scope);
  }
  for (a_type_ptr type = scope->types; type != NULL; type = type->next) {
    tidy_check_type(type);
  }
  for (a_routine_ptr rout = scope->routines; rout != NULL; rout = rout->next) {
    tidy_check_routine(rout, NULL);
  }
}

/* ========================================================================= */
/* EDG Hook Implementations                                                  */
/* ========================================================================= */

BEGIN_EDG_NAMESPACE

void cpp_driver(void) {
  fetch_pp_tokens = TRUE;
  expand_macros = FALSE;
  in_preprocessing_directive = TRUE;
  treat_newline_as_token = TRUE;
#if REFLECTION_ENABLING_POSSIBLE
  if (!C_mode()) reflection_enabled = TRUE;
#endif

  int line_tok_index = 0;
  int saw_leading_sharp = 0;

  for (;;) {
    a_token_kind tk = get_token();
    if (tk == tok_end_of_source) {
      break;
    }

    a_line_number phys_line = 0;
    a_const_char *fname = NULL;
    a_const_char *full_name = NULL;
    a_boolean at_end = FALSE;
    if (pos_curr_token.seq != 0) {
      (void)conv_seq_to_file_and_line(pos_curr_token.seq, &fname, &full_name,
                                      &phys_line, &at_end);
    }
    uint32_t col = (uint32_t)pos_curr_token.column;

    if (tk == tok_newline) {
      push_token(EDG_TOK_NEWLINE, (uint32_t)phys_line, col, "\n", 1);
      line_tok_index = 0;
      saw_leading_sharp = 0;
      exp_header_name = FALSE;
      exp_system_header_name = FALSE;
      continue;
    }

    const char *txt = start_of_curr_token;
    size_t len = (size_t)len_of_curr_token;
    int mapped = map_edg_token(tk);
    push_token(mapped, (uint32_t)phys_line, col, txt, len);

    exp_header_name = FALSE;
    exp_system_header_name = FALSE;
    if (line_tok_index == 0 && tk == tok_sharp) {
      saw_leading_sharp = 1;
    } else if (line_tok_index == 1 && saw_leading_sharp &&
               tk == tok_identifier && txt != NULL) {
      if ((len == 7 && memcmp(txt, "include", 7) == 0) ||
          (len == 12 && memcmp(txt, "include_next", 12) == 0) ||
          (len == 6 && memcmp(txt, "import", 6) == 0)) {
        exp_header_name = TRUE;
        exp_system_header_name = TRUE;
      }
    }
    line_tok_index++;
  }

  in_preprocessing_directive = FALSE;
  treat_newline_as_token = FALSE;
  exp_header_name = FALSE;
  exp_system_header_name = FALSE;
}

#if RECORD_MACRO_INVOCATIONS
/* Where each macro invocation written in the primary file begins and ends, as
   "@macro" entries: the IgnoreMacros options are applied outside the tree. */
static void tidy_note_macros(a_macro_invocation_record_block_ptr block) {
  if (block == NULL) return;
  tidy_note_macros(block->left_subtree);
  for (int i = 0; i < MACRO_INVOCATION_RECORDS_PER_BLOCK; ++i) {
    const a_macro_invocation_record &r = block->records[i];
    if (r.assoc_macro == NULL || r.parent_macro_index != NO_PARENT_MACRO_INVOCATION || r.start.seq == 0) continue;
    a_source_position from = null_source_position, to = null_source_position;
    from.seq = r.start.seq;
    to.seq = r.end.seq != 0 ? r.end.seq : r.start.seq;
    a_line_number line = 0, end_line = 0;
    if (!tidy_in_primary(&from, &line) || !tidy_in_primary(&to, &end_line)) continue;
    const std::string end = std::to_string(end_line) + " " +
        std::to_string(g_columns.byte_col((uint32_t)end_line, r.end.seq != 0 ? r.end.column : r.start.column));
    push_sem_diag(EDG_SEM_PLAIN, "@macro", (uint32_t)line, (uint32_t)r.start.column, end.c_str(), NULL);
  }
  tidy_note_macros(block->right_subtree);
}
#endif /* RECORD_MACRO_INVOCATIONS */

static void tidy_run_pass(void) {
  std::unordered_set<const void *> visited;
  g_visited = &visited;
  std::vector<a_routine_ptr> order;
  std::unordered_map<const void *, std::vector<a_routine_ptr>> graph;
  g_graph_order = &order;
  g_graph = &graph;
  g_instances.clear();
  tidy_check_scope(il_header.primary_scope);
  tidy_const_instances();
  tidy_report_recursion();
  g_graph = NULL;
  g_graph_order = NULL;
  g_visited = NULL;
}

static bool tidy_write_all(int fd, const void *data, size_t size) {
  const char *p = (const char *)data;
  while (size > 0) {
    const ssize_t n = write(fd, p, size);
    if (n <= 0) return false;
    p += n;
    size -= (size_t)n;
  }
  return true;
}

static bool tidy_read_all(FILE *in, void *data, size_t size) {
  return fread(data, 1, size, in) == size;
}

static bool tidy_read_string(FILE *in, char **out) {
  size_t n = 0;
  if (!tidy_read_all(in, &n, sizeof(n))) return false;
  if (n == (size_t)-1) {
    *out = NULL;
    return true;
  }
  *out = (char *)calloc(n + 1, 1);
  return *out != NULL && tidy_read_all(in, *out, n);
}

static void tidy_write_string(int fd, const char *s) {
  const size_t n = s != NULL ? strlen(s) : (size_t)-1;
  tidy_write_all(fd, &n, sizeof(n));
  if (s != NULL) tidy_write_all(fd, s, n);
}

/* The pass for header `index`, in a process of its own: the checks keep state
   in statics, which a fresh copy of the process starts without.  The findings
   are written to `fd`. */
static void tidy_header_child(size_t index, int fd) {
  g_target = g_headers[index];
  load_source(g_target);
  g_diag_count = 0; /* the parent's findings so far are not this header's */
  tidy_forget_diag_index();
  tidy_run_pass();
  for (size_t i = 0; i < g_diag_count; ++i) {
    const EdgSemanticDiag &d = g_diags[i];
    tidy_write_all(fd, &d, sizeof(d));
    tidy_write_string(fd, d.check);
    tidy_write_string(fd, d.message);
    tidy_write_string(fd, d.entity_name);
  }
  const EdgSemanticDiag end = {};
  tidy_write_all(fd, &end, sizeof(end));
  _exit(0);
}

static size_t tidy_cpu_count(void) {
  cpu_set_t set;
  if (sched_getaffinity(0, sizeof(set), &set) == 0 && CPU_COUNT(&set) > 0) {
    return (size_t)CPU_COUNT(&set);
  }
  return 1;
}

/* Runs every header's pass, as many at once as there are processors, and
   writes each one's output, after its length, to `out`. */
static void tidy_dispatch_header_passes(int out) {
  struct Job {
    size_t index;
    pid_t pid;
    int fd;
  };
  std::vector<std::string> results(g_header_count);
  std::vector<Job> running;
  std::vector<struct pollfd> polled;
  const size_t slots = tidy_cpu_count();
  size_t next = 0;
  while (next < g_header_count || !running.empty()) {
    while (next < g_header_count && running.size() < slots) {
      const size_t index = next++;
      int fd[2];
      if (pipe(fd) != 0) continue;
      const pid_t pid = fork();
      if (pid == 0) {
        close(out);
        close(fd[0]);
        for (const Job &job : running) close(job.fd);
        tidy_header_child(index, fd[1]);
      }
      close(fd[1]);
      if (pid < 0) {
        close(fd[0]);
        continue;
      }
      running.push_back(Job{index, pid, fd[0]});
    }
    if (running.empty()) continue;
    polled.clear();
    for (const Job &job : running) polled.push_back({job.fd, POLLIN, 0});
    if (poll(polled.data(), polled.size(), -1) < 0) continue;
    for (size_t i = running.size(); i-- > 0;) {
      if (polled[i].revents == 0) continue;
      char buf[1 << 16];
      const ssize_t n = read(running[i].fd, buf, sizeof(buf));
      if (n > 0) {
        results[running[i].index].append(buf, (size_t)n);
        continue;
      }
      close(running[i].fd);
      waitpid(running[i].pid, NULL, 0);
      running.erase(running.begin() + (std::ptrdiff_t)i);
    }
  }
  for (const std::string &result : results) {
    const size_t n = result.size();
    if (!tidy_write_all(out, &n, sizeof(n)) || !tidy_write_all(out, result.data(), n)) return;
  }
}

/* The findings of one header's pass, as its process wrote them. */
static void tidy_take_header_findings(size_t index, FILE *in) {
  static std::unordered_set<std::string> names; /* check names outlive the diags */
  bool complete = false;
  EdgSemanticDiag d;
  while (in != NULL && tidy_read_all(in, &d, sizeof(d))) {
    if (d.check == NULL) {
      complete = true;
      break;
    }
    char *check = NULL, *message = NULL, *entity = NULL;
    if (!tidy_read_string(in, &check) || !tidy_read_string(in, &message) ||
        !tidy_read_string(in, &entity) || check == NULL) {
      break;
    }
    push_sem_diag(d.check_kind, names.insert(check).first->c_str(), d.line, 1, message, entity);
    g_diags[g_diag_count - 1].col = d.col; /* already a byte column */
    g_diags[g_diag_count - 1].header = (int)index;
    free(check);
    free(message);
    free(entity);
  }
  if (!complete) {
    push_sem_diag(EDG_SEM_PLAIN, NULL, 0, 1, "", NULL);
    g_diags[g_diag_count - 1].header = (int)index;
  }
}

/* The primary file's pass, and beside it the headers'.  The process that hands
   these out is forked first, so that each of them starts clean.  The headers'
   findings are put ahead of the primary file's. */
static void tidy_run_passes(void) {
  int fd[2] = {-1, -1};
  pid_t pid = -1;
  if (g_header_count > 0 && pipe(fd) == 0) {
    pid = fork();
    if (pid == 0) {
      close(fd[0]);
      tidy_dispatch_header_passes(fd[1]);
      _exit(0);
    }
    close(fd[1]);
  }
  tidy_run_pass();
#if RECORD_MACRO_INVOCATIONS
  tidy_note_macros(il_header.root_macro_invocation_record_block);
#endif
  const size_t primary = g_diag_count;
  FILE *in = pid > 0 ? fdopen(fd[0], "rb") : NULL;
  std::string data;
  for (size_t i = 0; i < g_header_count; ++i) {
    size_t n = 0;
    FILE *one = NULL;
    if (in != NULL && tidy_read_all(in, &n, sizeof(n)) && n > 0) {
      data.resize(n);
      if (tidy_read_all(in, &data[0], n)) one = fmemopen(&data[0], n, "rb");
    }
    tidy_take_header_findings(i, one);
    if (one != NULL) fclose(one);
  }
  if (in != NULL) fclose(in);
  else if (pid > 0) close(fd[0]);
  if (pid > 0) waitpid(pid, NULL, 0);
  if (g_diag_count > primary) std::rotate(g_diags, g_diags + primary, g_diags + g_diag_count);
  tidy_forget_diag_index();
}

void back_end(void) {
  if (!g_semantic_active) return;
  tidy_run_passes();
}

END_EDG_NAMESPACE

/* ========================================================================= */
/* Public C Entry Points                                                     */
/* ========================================================================= */

extern "C" int edg_tidy_lex_file(const char *path, int is_cpp, int is_cuda,
                                 EdgRawToken **out_tokens, size_t *out_count) {
  static const int sigs[] = {SIGINT, SIGTERM, SIGXFSZ, SIGSEGV};
  struct sigaction saved[sizeof sigs / sizeof sigs[0]];
  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], NULL, &saved[i]);
  }

  g_tokens = NULL;
  g_token_count = 0;
  g_token_cap = 0;
  g_semantic_active = 0;
  load_source(path);

  const char *argv_buf[16];
  int argc = 0;
  argv_buf[argc++] = "edg-tidy";
  argv_buf[argc++] = "-E";
  argv_buf[argc++] = "-w";
  argv_buf[argc++] = "--clear_flag=use_predefined_macro_file";
  if (is_cpp) {
    argv_buf[argc++] = "--c++26";
    argv_buf[argc++] = "--set_flag=reflection";
    argv_buf[argc++] = "--g++";
  } else {
    argv_buf[argc++] = "--c";
    argv_buf[argc++] = "--c23";
    argv_buf[argc++] = "--gcc";
  }
  if (is_cuda) {
    argv_buf[argc++] = "--cuda";
  }
  argv_buf[argc++] = path;
  argv_buf[argc] = NULL;

  fflush(stdout);
  int saved_stdout = dup(STDOUT_FILENO);
  int devnull = open("/dev/null", O_WRONLY);
  if (devnull >= 0) {
    dup2(devnull, STDOUT_FILENO);
    close(devnull);
  }

  int status = EDG_MAIN(argc, (char **)argv_buf);

  fflush(stdout);
  if (saved_stdout >= 0) {
    dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdout);
  }

  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], &saved[i], NULL);
  }

  *out_tokens = g_tokens;
  *out_count = g_token_count;
  g_tokens = NULL;
  g_token_count = 0;
  g_token_cap = 0;
  return status;
}

extern "C" void edg_tidy_free_tokens(EdgRawToken *tokens, size_t count) {
  if (!tokens) return;
  for (size_t i = 0; i < count; i++) {
    free(tokens[i].text);
  }
  free(tokens);
}

extern "C" int edg_tidy_analyze_file(int argc, char **argv,
                                     const char *const *headers, size_t header_count,
                                     EdgSemanticDiag **out_diags, size_t *out_count) {
  static const int sigs[] = {SIGINT, SIGTERM, SIGXFSZ, SIGSEGV};
  struct sigaction saved[sizeof sigs / sizeof sigs[0]];
  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], NULL, &saved[i]);
  }

  g_diags = NULL;
  g_diag_count = 0;
  tidy_forget_diag_index();
  g_diag_cap = 0;
  g_semantic_active = 1;
  g_headers = headers;
  g_header_count = header_count;
  load_source(argv[argc - 1]); /* the primary source file is last */

  fflush(stdout);
  fflush(stderr);
  int saved_stdout = dup(STDOUT_FILENO);
  int saved_stderr = dup(STDERR_FILENO);
  int devnull = open("/dev/null", O_WRONLY);
  if (devnull >= 0) {
    dup2(devnull, STDOUT_FILENO);
    dup2(devnull, STDERR_FILENO);
    close(devnull);
  }

  int status = EDG_MAIN(argc, argv);

  fflush(stdout);
  fflush(stderr);
  if (saved_stdout >= 0) {
    dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdout);
  }
  if (saved_stderr >= 0) {
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stderr);
  }

  g_semantic_active = 0;
  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], &saved[i], NULL);
  }

  *out_diags = g_diags;
  *out_count = g_diag_count;
  g_diags = NULL;
  g_diag_count = 0;
  g_diag_cap = 0;
  return status;
}

extern "C" void edg_tidy_free_diags(EdgSemanticDiag *diags, size_t count) {
  if (!diags) return;
  for (size_t i = 0; i < count; i++) {
    free(diags[i].message);
    free(diags[i].entity_name);
  }
  free(diags);
}
