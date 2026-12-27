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
#include "edg_utf8_column.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
  d->line = line;
  d->col = g_columns.byte_col(line, col);
  d->message = msg ? strdup(msg) : strdup("");
  d->entity_name = entity_name ? strdup(entity_name) : NULL;
}

static a_boolean tidy_in_primary(a_source_position *pos, a_line_number *line_out) {
  a_const_char *file_name = NULL, *full_name = NULL;
  a_boolean at_end = FALSE;
  if (pos == NULL || pos->seq == 0) return FALSE;
  a_source_file_ptr sfp = conv_seq_to_file_and_line(pos->seq, &file_name, &full_name,
                                                    line_out, &at_end);
  return sfp == il_header.primary_source_file;
}

/* EDG's is_trivially_copyable_type() reads the class's symbol, which the front
   end has freed by the time the checks run.  This reads the IL alone, and says
   TRUE when it cannot tell. */
static a_boolean tidy_trivially_copyable(a_type_ptr t) {
  if (t == NULL) return TRUE;
  t = skip_typerefs(t);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union) return TRUE;
  if (t->variant.class_struct_union.any_virtual_base_classes ||
      t->variant.class_struct_union.any_virtual_functions_including_in_base_classes) {
    return FALSE;
  }
  a_class_type_supplement_ptr supp = t->variant.class_struct_union.extra_info;
  if (supp == NULL) return TRUE;
  for (a_base_class_ptr b = supp->base_classes; b != NULL; b = b->next) {
    if (b->direct && !tidy_trivially_copyable(b->type)) return FALSE;
  }
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (!tidy_trivially_copyable(f->type)) return FALSE;
  }
  if (supp->assoc_scope == NULL) return TRUE;
  for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->compiler_generated || r->is_defaulted || r->is_deleted) continue;
    if (r->special_kind == sfk_destructor) return FALSE;
    const a_boolean ctor = r->special_kind == sfk_constructor;
    if (!ctor && !(r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign)) continue;
    a_type_ptr ft = skip_typerefs(r->type);
    a_param_type_ptr p = ft->variant.routine.extra_info->param_type_list;
    if (p == NULL || (p->next != NULL && !p->next->has_default_arg)) continue;
    a_type_ptr pt = skip_typerefs(p->type);
    if (pt->kind == tk_pointer && pt->variant.pointer.is_reference) {
      pt = skip_typerefs(pt->variant.pointer.type);
    } else if (ctor) {
      continue;
    }
    if (pt == t) return FALSE; /* a user-provided copy or move */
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

static int edit_distance_1(const char *a, const char *b) {
  if (!a || !b) return 0;
  size_t la = strlen(a), lb = strlen(b);
  if (la < 3 || lb < 3) return 0;
  if (la == lb) {
    size_t diff = 0;
    for (size_t i = 0; i < la; i++) {
      if (a[i] != b[i]) {
        diff++;
        if (diff > 1) return 0;
      }
    }
    return diff == 1;
  }
  if (la + 1 == lb || lb + 1 == la) {
    const char *sh = la < lb ? a : b;
    const char *lg = la < lb ? b : a;
    size_t i = 0, j = 0, diff = 0;
    while (sh[i] && lg[j]) {
      if (sh[i] == lg[j]) {
        i++;
        j++;
      } else {
        diff++;
        if (diff > 1) return 0;
        j++;
      }
    }
    return 1;
  }
  return 0;
}

static const char *find_base_virtual_near_miss(a_type_ptr cls, const char *name) {
  if (!cls || !name || !name[0]) return NULL;
  a_class_type_supplement_ptr supp = class_type_supp(cls);
  if (!supp) return NULL;
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    a_type_ptr base = skip_typerefs(bc->type);
    if (!base || (base->kind != tk_class && base->kind != tk_struct)) continue;
    a_class_type_supplement_ptr bsupp = class_type_supp(base);
    if (!bsupp) continue;
    for (an_il_entity_list_entry_ptr e = bsupp->member_declarations; e != NULL; e = e->next) {
      if (e->entity.kind != iek_routine) continue;
      a_routine_ptr br = (a_routine_ptr)e->entity.ptr;
      if (!br || !br->is_virtual || br->special_kind != sfk_none) continue;
      const char *bname = tidy_name(&br->source_corresp);
      if (bname && edit_distance_1(name, bname)) return bname;
    }
    const char *rec = find_base_virtual_near_miss(base, name);
    if (rec) return rec;
  }
  return NULL;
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
static std::unordered_set<const void *> *g_mutated_vars = NULL;
static std::vector<a_variable_ptr> *g_local_vars = NULL;
static void tidy_check_expr(an_expr_node_ptr expr, a_boolean is_discarded_top);

static void tidy_check_dynamic_init(a_dynamic_init_ptr d) {
  if (d == NULL) return;
  switch (d->kind) {
    case dik_expression:
    case dik_class_result_via_ctor:
      tidy_check_expr(d->variant.expression, FALSE);
      break;
    case dik_constructor: {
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
        tidy_check_expr(a, FALSE);
      }
      break;
    }
    case dik_bitwise_copy:
      if (d->variant.bitwise_copy.source != NULL) {
        tidy_check_expr(d->variant.bitwise_copy.source, FALSE);
      }
      break;
    default:
      break;
  }
}

/* ---- Wave 6 ---- */

static void tidy_report(a_source_position *pos, const char *check, const char *msg,
                        const char *entity = NULL) {
  a_line_number line = 0;
  if (tidy_in_primary(pos, &line)) {
    /* An operand can be reached twice; say it once. */
    const uint32_t col = g_columns.byte_col((uint32_t)line, (uint32_t)pos->column);
    for (size_t i = 0; i < g_diag_count; ++i) {
      if (g_diags[i].line == (uint32_t)line && g_diags[i].col == col &&
          strcmp(g_diags[i].check, check) == 0 && strcmp(g_diags[i].message, msg) == 0) return;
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

static a_boolean tidy_is_signed_int(a_type_ptr t) {
  if (t == NULL) return FALSE;
  t = skip_typerefs(t);
  return t->kind == tk_integer && !t->variant.integer.bool_type &&
         !t->variant.integer.enum_type &&
         int_kind_is_signed[(int)t->variant.integer.int_kind];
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
  return t->kind == tk_integer &&
         (t->variant.integer.int_kind == ik_signed_char ||
          (t->variant.integer.int_kind == ik_char && int_kind_is_signed[(int)ik_char]));
}

/* bugprone-signed-char-misuse: `e` is being stored into a wider integer. */
static void tidy_check_signed_char_store(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_cast) return;
  an_expr_node_ptr in = e->variant.operation.operands;
  a_type_ptr dst = e->type ? skip_typerefs(e->type) : NULL;
  if (in == NULL || in->kind == enk_constant || dst == NULL || dst->kind != tk_integer ||
      dst->variant.integer.bool_type || dst->size <= 1 || !tidy_is_signed_char(in->type) ||
      tidy_as_written(e) == e) {
    return;
  }
  tidy_report(&in->expr_range.start, "bugprone-signed-char-misuse",
              "'signed char' to wider integer conversion; consider casting to 'unsigned char' first");
}

static void tidy_check_wave6_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL) return;
  a_type_ptr first = ops->type ? skip_typerefs(ops->type) : NULL;

  if (op == eok_assign && ops->next != NULL) tidy_check_signed_char_store(ops->next);
  if ((op == eok_eq || op == eok_ne) && ops->next != NULL) {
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

  if (op == eok_dot_field || op == eok_points_to_field) {
    a_type_ptr obj = first;
    if (op == eok_points_to_field && obj && obj->kind == tk_pointer) {
      obj = skip_typerefs(obj->variant.pointer.type);
    }
    if (obj && obj->kind == tk_union && ops->next != NULL) {
      tidy_report(&ops->next->expr_range.start, "cppcoreguidelines-pro-type-union-access",
                  "do not access members of unions; use (boost::)variant instead");
    }
  }

  const a_boolean on_pointer = first != NULL && first->kind == tk_pointer &&
                               !first->variant.pointer.is_reference;
  const char *arith = "do not use pointer arithmetic";
  if (op == eok_padd || op == eok_psubtract || op == eok_padd_assign ||
      op == eok_psubtract_assign) {
    tidy_report(&expr->position, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
  } else if (on_pointer && (op == eok_pre_incr || op == eok_post_incr ||
                            op == eok_pre_decr || op == eok_post_decr)) {
    tidy_report(&expr->position, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
  } else if (op == eok_subscript) {
    an_expr_node_ptr base = tidy_as_written(ops);
    const a_boolean of_array = base != NULL && base->kind == enk_operation &&
                               base->variant.operation.kind == eok_array_to_pointer;
    if (of_array) {
      an_expr_node_ptr index = tidy_as_written(ops->next);
      if (index != NULL && index->kind != enk_constant) {
        tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-bounds-constant-array-index",
                    "do not use array subscript when the index is not an integer constant expression");
      }
    } else {
      tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-bounds-pointer-arithmetic", arith);
    }
  }

  const a_boolean unary_bit = op == eok_complement;
  if (unary_bit || op == eok_and || op == eok_or || op == eok_xor || op == eok_shiftl ||
      op == eok_shiftr || op == eok_and_assign || op == eok_or_assign ||
      op == eok_xor_assign || op == eok_shiftl_assign || op == eok_shiftr_assign) {
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
      an_expr_node_ptr w = tidy_as_written(o);
      if (w != NULL && tidy_is_signed_int(w->type)) {
        a_source_position at = o->expr_range.start;
        tidy_report(&at, "hicpp-signed-bitwise",
                    unary_bit ? "use of a signed integer operand with a unary bitwise operator"
                              : "use of a signed integer operand with a binary bitwise operator");
        break;
      }
    }
  }

  if (op == eok_derived_class_cast) {
    /* tier2_checks.cc keeps this only where the source says static_cast. */
    tidy_report(&expr->expr_range.start, "cppcoreguidelines-pro-type-static-cast-downcast",
                "do not use static_cast to downcast from a base to a derived class; use dynamic_cast instead");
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
        const char *mn = tidy_name(&mid->source_corresp);
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "qualified name '%s::%s' refers to a member overridden in subclass; did you mean '%s'?",
                 tn ? tn : "?", fname, mn ? mn : "?");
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
    if (first == NULL && !f->has_initializer &&
        (di->kind == dik_constant || di->kind == dik_zero) && !is_class) {
      char msg[256];
      snprintf(msg, sizeof(msg), "use default member initializer for '%s'", fname);
      tidy_report(&f->source_corresp.decl_position, "modernize-use-default-member-init", msg, fname);
    }
  }

  if (delegating || rout->is_defaulted || rout->compiler_generated) return;
  if (fscope->assoc_block != NULL) tidy_assigned_in(fscope->assoc_block, initialized);
  std::string missing;
  for (a_field_ptr f = cls->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    const a_boolean scalar = ft->kind == tk_integer || ft->kind == tk_float ||
                             (ft->kind == tk_pointer && !ft->variant.pointer.is_reference);
    const char *fname = tidy_name(&f->source_corresp);
    if (!scalar || fname == NULL || f->has_initializer || initialized.count(f)) continue;
    if (!missing.empty()) missing += ", ";
    missing += fname;
  }
  if (!missing.empty()) {
    const std::string msg = "constructor does not initialize these fields: " + missing;
    push_sem_diag(EDG_SEM_PLAIN, "cppcoreguidelines-pro-type-member-init", line, col, msg.c_str(), NULL);
  }
}

/* ---- Wave 7 ---- */

static int tidy_precedence(an_expr_operator_kind op) {
  switch (op) {
    case eok_multiply: case eok_divide: case eok_remainder: return 10;
    case eok_add: case eok_subtract: case eok_padd: case eok_psubtract: return 9;
    case eok_shiftl: case eok_shiftr: return 8;
    case eok_and: return 5;
    case eok_xor: return 4;
    case eok_or: return 3;
    default: return 0;
  }
}

static void tidy_check_wave7_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (ops == NULL) return;
  const int prec = tidy_precedence(op);
  for (an_expr_node_ptr o = ops; prec != 0 && o != NULL; o = o->next) {
    an_expr_node_ptr w = tidy_as_written(o);
    if (w == NULL || w->kind != enk_operation) continue;
    if (tidy_precedence(w->variant.operation.kind) <= prec) continue;
    const an_expr_operator_kind inner = w->variant.operation.kind;
    const char *mine = op == eok_multiply ? "*" : op == eok_add || op == eok_padd ? "+"
                       : op == eok_subtract || op == eok_psubtract ? "-" : op == eok_shiftl ? "<<"
                       : op == eok_shiftr ? ">>" : op == eok_and ? "&" : op == eok_xor ? "^" : "|";
    const char *theirs = inner == eok_multiply ? "*" : inner == eok_divide ? "/"
                         : inner == eok_remainder ? "%" : inner == eok_add || inner == eok_padd ? "+"
                         : inner == eok_subtract || inner == eok_psubtract ? "-"
                         : inner == eok_shiftl ? "<<" : inner == eok_shiftr ? ">>"
                         : inner == eok_and ? "&" : "^";
    char msg[160];
    snprintf(msg, sizeof(msg),
             "'%s' has higher precedence than '%s'; add parentheses to explicitly specify the order of operations",
             theirs, mine);
    /* tier2_checks.cc drops it where the source has the parentheses. */
    tidy_report(&w->expr_range.start, "readability-math-missing-parentheses", msg);
  }

  if ((op == eok_lt || op == eok_gt || op == eok_le || op == eok_ge || op == eok_eq || op == eok_ne) &&
      ops->next != NULL) {
    int sides = 0;
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
      an_expr_node_ptr w = tidy_as_written(o);
      a_type_ptr t = w && w->type ? skip_typerefs(w->type) : NULL;
      if (t == NULL || t->kind != tk_integer || t->variant.integer.bool_type ||
          t->variant.integer.enum_type || w->kind == enk_constant ||
          t->variant.integer.int_kind == ik_char) return;
      sides |= int_kind_is_signed[(int)t->variant.integer.int_kind] ? 1 : 2;
    }
    if (sides == 3) {
      tidy_report(&expr->expr_range.start, "modernize-use-integer-sign-comparison",
                  "comparison between 'signed' and 'unsigned' integers");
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

static a_boolean tidy_is_interface(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->variant.class_struct_union.field_list != NULL) return FALSE;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r && !r->compiler_generated && r->special_kind == sfk_none && !r->pure_virtual &&
        r->storage_class != sc_static) return FALSE;
  }
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!tidy_is_interface(bc->type)) return FALSE;
  }
  return TRUE;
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
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r == NULL || r->compiler_generated || r->special_kind != sfk_none ||
        r->storage_class == sc_static) continue;
    const char *rn = tidy_name(&r->source_corresp);
    a_type_ptr base = NULL;
    a_routine_ptr over = rn ? tidy_find_base_method(type, r, &base) : NULL;
    if (over == NULL) continue;
    const char *bn = tidy_name(&base->source_corresp);
    char msg[512];
    if (!r->is_virtual && !over->is_virtual) {
      snprintf(msg, sizeof(msg), "'%s::%s' shadows method with the same name in class '%s'", cname, rn,
               bn ? bn : "?");
      tidy_report(&r->source_corresp.decl_position, "bugprone-derived-method-shadowing-base-method", msg);
    } else if (r->is_virtual && r->source_corresp.access != over->source_corresp.access) {
      snprintf(msg, sizeof(msg), "visibility of function '%s' is changed from %s in class '%s' to %s", rn,
               tidy_access_name((an_access_specifier)over->source_corresp.access), bn ? bn : "?",
               tidy_access_name((an_access_specifier)r->source_corresp.access));
      tidy_report(&r->source_corresp.decl_position, "misc-override-with-different-visibility", msg);
    }
  }
}

static void tidy_check_length(a_source_correspondence *sc, const char *what) {
  const char *name = tidy_name(sc);
  if (name == NULL || name[0] == '\0' || name[1] == '\0') {
    if (name == NULL || name[0] == '\0') return;
  } else if (name[2] != '\0') {
    return;
  }
  /* clang-tidy's default exceptions: loop counters, `e` in a catch, `n` parameters. */
  if (name[1] == '\0') {
    if (strcmp(what, "parameter") == 0 && name[0] == 'n') return;
    if (strcmp(what, "loop variable") == 0 && strchr("ijk_", name[0])) return;
    if (strcmp(what, "exception variable") == 0 && name[0] == 'e') return;
  }
  char msg[160];
  snprintf(msg, sizeof(msg), "%s name '%s' is too short, expected at least 3 characters",
           strcmp(what, "loop variable") == 0 ? "variable" : what, name);
  tidy_report(&sc->decl_position, "readability-identifier-length", msg, name);
}

/* An object built by name and dropped at once: `Lock(m);`. */
static void tidy_check_unused_raii(a_statement_ptr s) {
  if (s->next == NULL || s->compiler_generated) return;
  an_expr_node_ptr e = s->expr;
  if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e != NULL && e->kind == enk_operation && e->variant.operation.operands != NULL &&
      e->variant.operation.kind == eok_cast) {
    e = e->variant.operation.operands;
  }
  if (e == NULL || e->kind != enk_temp_init || e->variant.init.dynamic_init == NULL) return;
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

static a_boolean tidy_enum_has_zero(a_type_ptr t) {
  for (a_constant_ptr c = t->variant.integer.enum_info.constant_list; c != NULL; c = c->next) {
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
    if (t != NULL && t->kind == tk_integer && t->variant.integer.enum_type && !tidy_enum_has_zero(t)) {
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

/* A namespace-scope object built by a constructor at run time. */
static void tidy_check_static_object(a_variable_ptr v) {
  if (v->compiler_generated || v->storage_class == sc_extern || v->is_constexpr) return;
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind != tk_class && t->kind != tk_struct) return;
  if (v->init_kind != initk_dynamic || v->initializer.dynamic == NULL ||
      v->initializer.dynamic->kind != dik_constructor) return;
  a_routine_ptr ctor = v->initializer.dynamic->variant.constructor.ptr;
  if (ctor == NULL || ctor->is_declared_constexpr) return;
  a_source_position start = v->source_corresp.decl_position;
  /* tier2_checks.cc moves this one to the start of the declaration. */
  tidy_report(&start, "fuchsia-statically-constructed-objects",
              "static objects are disallowed; if possible, use a constexpr constructor instead");
  a_type_ptr ft = skip_typerefs(ctor->type);
  if (!ctor->compiler_generated && ft->variant.routine.extra_info->exception_specification == NULL) {
    const char *name = tidy_name(&v->source_corresp);
    char msg[256];
    snprintf(msg, sizeof(msg),
             "initialization of '%s' with static storage duration may throw an exception that cannot be caught",
             name ? name : "?");
    tidy_report(&start, "bugprone-throwing-static-initialization", msg);
  }
}

/* Semantic hooks of the ext/ files: each registers what it looks at. */
struct SemExtension {
  void (*expr)(an_expr_node_ptr) = NULL;
  void (*statement)(a_statement_ptr) = NULL;
  void (*routine)(a_routine_ptr, a_type_ptr owner) = NULL;
  void (*type)(a_type_ptr) = NULL;
  void (*scope)(a_scope_ptr) = NULL;
};
static std::vector<SemExtension> &sem_extensions() {
  static std::vector<SemExtension> v;
  return v;
}
struct RegisterSem {
  explicit RegisterSem(const SemExtension &e) { sem_extensions().push_back(e); }
};

#include "ext/bugprone.inc"
#include "ext/modern.inc"
#include "ext/core.inc"
#include "ext/libs.inc"

static void tidy_check_expr(an_expr_node_ptr expr, a_boolean is_discarded_top) {
  if (expr == NULL) return;
  for (const SemExtension &e : sem_extensions()) {
    if (e.expr != NULL) e.expr(expr);
  }

  if (expr->kind == enk_throw && expr->variant.throw_info != NULL) {
    a_throw_supplement_ptr ts = expr->variant.throw_info;
    a_type_ptr t = ts->type ? skip_typerefs(ts->type) : NULL;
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
  if (expr->kind == enk_temp_init) {
    tidy_check_dynamic_init(expr->variant.init.dynamic_init);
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
    tidy_check_wave7_operation(expr);
    tidy_check_wave8_operation(expr);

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
      if (is_implicit && n_in_prim) {
        a_type_ptr dst = skip_typerefs(expr->type);
        a_type_ptr src = skip_typerefs(ops->type);
        if (dst && src) {
          /* bugprone-narrowing-conversions */
          if (dst->kind == tk_integer && !dst->variant.integer.bool_type &&
              src->kind == tk_float) {
            push_sem_diag(EDG_SEM_NARROWING_CONVERSION, "bugprone-narrowing-conversions",
                          (uint32_t)nline, ncol,
                          "narrowing conversion from floating-point type to integer type", NULL);
          } else if (dst->kind == tk_integer && !dst->variant.integer.bool_type &&
                     src->kind == tk_integer && !src->variant.integer.bool_type &&
                     ops->kind != enk_constant &&
                     dst->size < src->size) {
            push_sem_diag(EDG_SEM_NARROWING_CONVERSION, "bugprone-narrowing-conversions",
                          (uint32_t)nline, ncol,
                          "narrowing conversion from wider integer type to narrower integer type", NULL);
          }
          /* bugprone-integer-division: int / int implicitly converted to float/double */
          if (dst->kind == tk_float && src->kind == tk_integer &&
              ops->kind == enk_operation && ops->variant.operation.kind == eok_divide) {
            push_sem_diag(EDG_SEM_INTEGER_DIVISION, "bugprone-integer-division",
                          (uint32_t)nline, ncol,
                          "result of integer division used in a floating point context; possible loss of precision",
                          NULL);
          }
          /* bugprone-implicit-widening-of-multiplication-result */
          if (dst->kind == tk_integer && !dst->variant.integer.bool_type &&
              src->kind == tk_integer && !src->variant.integer.bool_type &&
              dst->size > src->size &&
              ops->kind == enk_operation && ops->variant.operation.kind == eok_multiply) {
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

    /* Track mutations through `this` and local variables for const-correctness */
    if (op == eok_assign || op == eok_add_assign || op == eok_subtract_assign ||
        op == eok_multiply_assign || op == eok_divide_assign || op == eok_remainder_assign ||
        op == eok_shiftl_assign || op == eok_shiftr_assign || op == eok_and_assign ||
        op == eok_or_assign ||
        op == eok_pre_incr || op == eok_post_incr ||
        op == eok_pre_decr || op == eok_post_decr) {
      g_body_mutates_this = TRUE;
      if (g_mutated_vars && ops != NULL) {
        an_expr_node_ptr lhs = ops;
        while (lhs && lhs->kind == enk_operation && lhs->variant.operation.kind != eok_call &&
               lhs->variant.operation.operands != NULL) {
          lhs = lhs->variant.operation.operands;
        }
        if (lhs && lhs->kind == enk_variable && lhs->variant.variable.ptr != NULL) {
          g_mutated_vars->insert(lhs->variant.variable.ptr);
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
        a_boolean is_zero_const = FALSE;
        if (ops->kind == enk_constant && ops->variant.constant.ptr != NULL &&
            ops->variant.constant.ptr->kind == ck_integer) {
          a_host_large_integer v = 0;
          a_boolean err = FALSE;
          a_boolean is_sig = int_kind_is_signed[(int)src->variant.integer.int_kind];
          conv_integer_value_to_host_large_integer(&ops->variant.constant.ptr->variant.integer_value,
                                                   is_sig, &v, &err);
          if (!err && v == 0) is_zero_const = TRUE;
        }
        if (!is_zero_const) {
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
      if (in_prim && ops->kind == enk_operation &&
          (ops->variant.operation.kind == eok_dot_static ||
           ops->variant.operation.kind == eok_points_to_static)) {
        push_sem_diag(EDG_SEM_STATIC_THROUGH_INSTANCE,
                      "readability-static-accessed-through-instance",
                      (uint32_t)eline, ecol,
                      "static member accessed through instance; use class name instead", NULL);
      }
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
        /* misc-no-recursion: direct recursive call */
        if (g_curr_routine != NULL && callee == g_curr_routine) {
          const char *rec_name = tidy_name(&callee->source_corresp);
          char rmsg[512];
          snprintf(rmsg, sizeof(rmsg), "function '%s' is within a recursive call chain",
                   rec_name ? rec_name : "function");
          push_sem_diag(EDG_SEM_NO_RECURSION, "misc-no-recursion",
                        (uint32_t)eline, ecol, rmsg, rec_name);
        }
        /* If calling a non-const member function, treat as potentially mutating `this` and receiver */
        if (callee->source_corresp.is_class_member && callee->storage_class != sc_static) {
          a_type_ptr crt_m = skip_typerefs(callee->type);
          if (crt_m && crt_m->kind == tk_routine && crt_m->variant.routine.extra_info &&
              (crt_m->variant.routine.extra_info->qualifiers & TQ_CONST) == 0) {
            g_body_mutates_this = TRUE;
            if (g_mutated_vars && ops->next != NULL) {
              an_expr_node_ptr recv = ops->next;
              while (recv && recv->kind == enk_operation && recv->variant.operation.kind != eok_call &&
                     recv->variant.operation.operands != NULL) {
                recv = recv->variant.operation.operands;
              }
              if (recv && recv->kind == enk_variable && recv->variant.variable.ptr != NULL) {
                g_mutated_vars->insert(recv->variant.variable.ptr);
              }
            }
          }
          /* bugprone-string-integer-assignment: std::basic_string::operator=(char) called with int */
          if (callee->special_kind == sfk_operator &&
              (callee->variant.opname_kind == onk_assign ||
               callee->variant.opname_kind == onk_plus_assign) &&
              ops->next != NULL) {
            a_type_ptr owner_t = parent_class_of(callee);
            const char *oname = owner_t ? tidy_name(&owner_t->source_corresp) : NULL;
            if (oname && strstr(oname, "basic_string") != NULL) {
              an_expr_node_ptr rhs = ops->next->next ? ops->next->next : ops->next;
              while (rhs && rhs->kind == enk_operation && rhs->variant.operation.kind != eok_call &&
                     rhs->variant.operation.operands != NULL) {
                rhs = rhs->variant.operation.operands;
              }
              a_type_ptr rt_rhs = rhs ? skip_typerefs(rhs->type) : NULL;
              if (rt_rhs && rt_rhs->kind == tk_integer &&
                  rt_rhs->variant.integer.int_kind != ik_char &&
                  rt_rhs->variant.integer.int_kind != ik_signed_char &&
                  rt_rhs->variant.integer.int_kind != ik_unsigned_char &&
                  !rt_rhs->variant.integer.bool_type) {
                push_sem_diag(EDG_SEM_STRING_INT_ASSIGN, "bugprone-string-integer-assignment",
                              (uint32_t)eline, ecol,
                              "an integer is interpreted as a character code when assigning to std::string; if this is intended, cast the integer to 'char'",
                              NULL);
              }
            }
          }
        }
        /* readability-static-accessed-through-instance: obj.static_fn() */
        if (ops->kind == enk_operation &&
            (ops->variant.operation.kind == eok_dot_static ||
             ops->variant.operation.kind == eok_points_to_static)) {
          push_sem_diag(EDG_SEM_STATIC_THROUGH_INSTANCE,
                        "readability-static-accessed-through-instance",
                        (uint32_t)eline, ecol,
                        "static member accessed through instance; use class name instead", NULL);
        }
        const char *cname = tidy_name(&callee->source_corresp);
        /* bugprone-unused-return-value */
        if (is_discarded_top) {
          a_type_ptr rt = skip_typerefs(callee->type);
          a_type_ptr ret_t = (rt && rt->kind == tk_routine)
                                 ? skip_typerefs(rt->variant.routine.return_type)
                                 : NULL;
          if (ret_t && ret_t->kind != tk_void) {
            bool must_use = callee->has_nodiscard_attribute != 0;
            if (!must_use && cname) {
              must_use = (strcmp(cname, "malloc") == 0 || strcmp(cname, "calloc") == 0 ||
                          strcmp(cname, "realloc") == 0 || strcmp(cname, "empty") == 0);
            }
            if (must_use) {
              char msg[512];
              snprintf(msg, sizeof(msg), "the value returned by '%s' should not be discarded",
                       cname ? cname : "function");
              push_sem_diag(EDG_SEM_UNUSED_RETURN_VALUE, "bugprone-unused-return-value",
                            (uint32_t)eline, ecol, msg, cname);
            }
          }
        }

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
              if ((aq & TQ_CONST) != 0) {
                push_sem_diag(EDG_SEM_MOVE_CONST_ARG, "performance-move-const-arg",
                              (uint32_t)eline, ecol,
                              "std::move of a const-qualified variable has no effect; remove std::move()",
                              NULL);
              } else if (abase && (abase->kind == tk_integer || abase->kind == tk_float ||
                                   abase->kind == tk_pointer || abase->kind == tk_enum)) {
                push_sem_diag(EDG_SEM_MOVE_CONST_ARG, "performance-move-const-arg",
                              (uint32_t)eline, ecol,
                              "std::move of a trivially-copyable type has no effect; remove std::move()",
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
              callee->storage_class != sc_static && arg) {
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

    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) {
      an_expr_node_ptr w = tidy_as_written(o);
      if (op != eok_subscript && w != NULL && w->kind == enk_operation &&
          w->variant.operation.kind == eok_array_to_pointer &&
          w->variant.operation.operands != NULL &&
          w->variant.operation.operands->kind != enk_constant) {
        tidy_report(&w->variant.operation.operands->expr_range.start,
                    "cppcoreguidelines-pro-bounds-array-to-pointer-decay",
                    "do not implicitly decay an array into a pointer; consider using gsl::array_view or an explicit cast instead");
      }
      tidy_check_expr(o, FALSE);
    }
  }
}

static a_boolean stmt_contains_exit_or_mod(a_statement_ptr stmt, a_variable_ptr var) {
  for (a_statement_ptr s = stmt; s != NULL; s = s->next) {
    if (s->kind == stmk_return || s->kind == stmk_goto || s->kind == stmk_asm) {
      return TRUE;
    }
    if (s->kind == stmk_block && stmt_contains_exit_or_mod(s->variant.block.statements, var)) {
      return TRUE;
    }
    if (s->kind == stmk_if) {
      if (stmt_contains_exit_or_mod(s->variant.if_stmt.then_statement, var) ||
          stmt_contains_exit_or_mod(s->variant.if_stmt.else_statement, var)) {
        return TRUE;
      }
    }
    if (s->kind == stmk_expr && s->expr != NULL) {
      /* Conservative: any call, assignment, or inc/dec in the loop body might exit or modify */
      an_expr_node_ptr e = s->expr;
      if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
      if (e && e->kind == enk_operation) {
        an_expr_operator_kind k = e->variant.operation.kind;
        if (k == eok_call || k == eok_assign || k == eok_pre_incr || k == eok_post_incr ||
            k == eok_pre_decr || k == eok_post_decr || k == eok_add_assign ||
            k == eok_subtract_assign || k == eok_multiply_assign || k == eok_divide_assign ||
            k == eok_and_assign || k == eok_or_assign) {
          return TRUE;
        }
      }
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
                parent_class_of(tc) == g_curr_owner_class) {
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
        break;
      case stmk_init: {
        /* performance-unnecessary-copy-initialization: `T copy = fn_returning_const_ref();` */
        a_dynamic_init_ptr di = s->variant.dynamic_init;
        if (di != NULL && di->kind == dik_expression) {
          tidy_check_signed_char_store(di->variant.expression);
        }
        if (di != NULL && di->variable != NULL && !di->variable->compiler_generated &&
            di->variable->type != NULL) {
          a_type_ptr vt = skip_typerefs(di->variable->type);
          if (vt && (vt->kind == tk_class || vt->kind == tk_struct) &&
              !tidy_trivially_copyable(vt)) {
            an_expr_node_ptr init_e = NULL;
            if (di->kind == dik_expression || di->kind == dik_class_result_via_ctor) {
              init_e = di->variant.expression;
            } else if (di->kind == dik_constructor) {
              init_e = di->variant.constructor.args;
            }
            for (int g = 0; init_e && g < 8; ++g) {
              if (init_e->kind == enk_operation && init_e->variant.operation.kind != eok_call &&
                  init_e->variant.operation.operands != NULL) {
                init_e = init_e->variant.operation.operands;
                continue;
              }
              break;
            }
            if (init_e && init_e->kind == enk_operation &&
                init_e->variant.operation.kind == eok_call &&
                init_e->variant.operation.operands != NULL) {
              an_expr_node_ptr fn = init_e->variant.operation.operands;
              while (fn && fn->kind == enk_operation && fn->variant.operation.operands) {
                fn = fn->variant.operation.operands;
              }
              if (fn && fn->kind == enk_routine && fn->variant.routine.ptr) {
                a_type_ptr fnt = skip_typerefs(fn->variant.routine.ptr->type);
                a_type_ptr ret = (fnt && fnt->kind == tk_routine)
                                     ? skip_typerefs(fnt->variant.routine.return_type)
                                     : NULL;
                if (ret && ret->kind == tk_pointer && ret->variant.pointer.is_reference &&
                    (f_get_type_qualifiers(ret->variant.pointer.type, TRUE) & TQ_CONST) != 0) {
                  a_line_number cl = 0;
                  if (tidy_in_primary(&di->variable->source_corresp.decl_position, &cl)) {
                    const char *vn = tidy_name(&di->variable->source_corresp);
                    char msg[512];
                    snprintf(msg, sizeof(msg),
                             "the variable '%s' is copy-constructed from a const reference; consider making it a const reference",
                             vn ? vn : "var");
                    push_sem_diag(EDG_SEM_UNNECESSARY_COPY_INIT,
                                  "performance-unnecessary-copy-initialization",
                                  (uint32_t)cl,
                                  (uint32_t)di->variable->source_corresp.decl_position.column,
                                  msg, vn);
                  }
                }
              }
            }
          }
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
          /* bugprone-return-const-ref-from-parameter */
          if (lv->is_parameter && g_curr_routine != NULL) {
            a_type_ptr rft = skip_typerefs(g_curr_routine->type);
            a_type_ptr rret = (rft && rft->kind == tk_routine)
                                  ? skip_typerefs(rft->variant.routine.return_type)
                                  : NULL;
            a_type_ptr lpt = skip_typerefs(lv->type);
            if (rret && rret->kind == tk_pointer && rret->variant.pointer.is_reference &&
                (f_get_type_qualifiers(rret->variant.pointer.type, TRUE) & TQ_CONST) != 0 &&
                lpt && lpt->kind == tk_pointer && lpt->variant.pointer.is_reference &&
                (f_get_type_qualifiers(lpt->variant.pointer.type, TRUE) & TQ_CONST) != 0) {
              a_line_number rline = 0;
              if (tidy_in_primary(&s->position, &rline)) {
                push_sem_diag(EDG_SEM_RETURN_CONST_REF_PARAM,
                              "bugprone-return-const-ref-from-parameter",
                              (uint32_t)rline, (uint32_t)s->position.column,
                              "returning a constant reference parameter may cause use-after-free when the parameter is bound to a temporary",
                              tidy_name(&lv->source_corresp));
              }
            }
          }
          if (!lv->is_parameter && !lv->is_this_parameter &&
              lv->storage_class != sc_static && lv->type != NULL) {
            a_type_qualifier_set lq = f_get_type_qualifiers(lv->type, /*top_level=*/TRUE);
            a_type_ptr lbase = skip_typerefs(lv->type);
            if ((lq & TQ_CONST) != 0 && lbase != NULL &&
                (lbase->kind == tk_class || lbase->kind == tk_struct) &&
                !tidy_trivially_copyable(lbase)) {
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
              parent_class_of(rctor) == rret &&
              s->expr == NULL) {
            a_line_number rline = 0;
            if (tidy_in_primary(&s->position, &rline)) {
              push_sem_diag(EDG_SEM_RETURN_BRACED_INIT, "modernize-return-braced-init-list",
                            (uint32_t)rline, (uint32_t)s->position.column,
                            "avoid repeating the return type from the declaration; use a braced initializer list instead",
                            NULL);
            }
          }
        }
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
                                  (uint32_t)iline, (uint32_t)s->position.column,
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
        /* bugprone-infinite-loop: while (cond_var) with no mutation or exit in body */
        if (s->kind == stmk_while && s->expr != NULL) {
          an_expr_node_ptr cond = s->expr;
          for (int g = 0; cond && g < 8; ++g) {
            if (cond->kind == enk_operation && cond->variant.operation.kind != eok_call &&
                cond->variant.operation.operands != NULL) {
              cond = cond->variant.operation.operands;
              continue;
            }
            break;
          }
          if (cond && cond->kind == enk_variable && cond->variant.variable.ptr != NULL &&
              !cond->variant.variable.ptr->address_taken &&
              !stmt_contains_exit_or_mod(s->variant.loop_statement, cond->variant.variable.ptr)) {
            a_line_number wline = 0;
            if (tidy_in_primary(&s->position, &wline)) {
              push_sem_diag(EDG_SEM_INFINITE_LOOP, "bugprone-infinite-loop",
                            (uint32_t)wline, (uint32_t)s->position.column,
                            "this loop is infinite; none of its condition variables are updated in the loop body",
                            NULL);
            }
          }
        }
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        tidy_check_stmt(s->variant.loop_statement);
        break;
      }
      case stmk_range_based_for: {
        /* performance-for-range-copy: range-for variable copied by value for non-trivial class */
        if (s->variant.range_based_for_loop.extra_info != NULL) {
          a_variable_ptr iv = s->variant.range_based_for_loop.extra_info->iterator;
          if (iv != NULL && !iv->compiler_generated && iv->type != NULL) {
            a_type_ptr it = skip_typerefs(iv->type);
            if (it != NULL && (it->kind == tk_class || it->kind == tk_struct) &&
                !tidy_trivially_copyable(it)) {
              a_line_number fline = 0;
              if (tidy_in_primary(&iv->source_corresp.decl_position, &fline)) {
                const char *iname = tidy_name(&iv->source_corresp);
                char msg[512];
                snprintf(msg, sizeof(msg),
                         "loop variable '%s' creates a copy from type; consider making it a const reference",
                         iname ? iname : "var");
                push_sem_diag(EDG_SEM_FOR_RANGE_COPY, "performance-for-range-copy",
                              (uint32_t)fline, (uint32_t)iv->source_corresp.decl_position.column,
                              msg, iname);
              }
            }
          }
        }
        tidy_check_stmt(s->variant.range_based_for_loop.statement);
        break;
      }
      case stmk_for:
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
        if (s->expr) tidy_check_expr(s->expr, FALSE);
        tidy_check_stmt(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          tidy_check_stmt(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
            if (h->parameter != NULL && h->parameter->type != NULL) {
              a_type_ptr ht = skip_typerefs(h->parameter->type);
              a_line_number hline = 0;
              if (ht != NULL && tidy_in_primary(&h->catch_position, &hline)) {
                if (ht->kind == tk_pointer && !ht->variant.pointer.is_reference &&
                    !ht->variant.pointer.is_rvalue_reference) {
                  push_sem_diag(EDG_SEM_THROW_VAL_CATCH_REF,
                                "misc-throw-by-value-catch-by-reference",
                                (uint32_t)hline, (uint32_t)h->catch_position.column,
                                "catch handler catches a pointer value; should throw a non-pointer value and catch by reference instead",
                                NULL);
                } else if (ht->kind == tk_class || ht->kind == tk_struct) {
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

static void tidy_check_local_var_list(const std::vector<a_variable_ptr> &locals,
                                      const std::unordered_set<const void *> &mutated_vars) {
  for (a_variable_ptr lv : locals) {
    if (lv == NULL || lv->compiler_generated || lv->is_parameter || lv->is_this_parameter) continue;
    if (lv->storage_class == sc_extern || lv->storage_class == sc_static) continue;
    a_line_number lvline = 0;
    if (!tidy_in_primary(&lv->source_corresp.decl_position, &lvline)) continue;
    uint32_t lvcol = (uint32_t)lv->source_corresp.decl_position.column;
    const char *lvname = tidy_name(&lv->source_corresp);
    a_type_ptr lvt = skip_typerefs(lv->type);
    if (!lvt) continue;
    tidy_check_length(&lv->source_corresp, "variable");

    /* cppcoreguidelines-pro-type-member-init: a record left uninitialized */
    if (lv->init_kind == initk_none && (lvt->kind == tk_class || lvt->kind == tk_struct)) {
      for (a_field_ptr f = lvt->variant.class_struct_union.field_list; f != NULL; f = f->next) {
        a_type_ptr ft = skip_typerefs(f->type);
        if (!f->has_initializer &&
            (ft->kind == tk_integer || ft->kind == tk_float ||
             (ft->kind == tk_pointer && !ft->variant.pointer.is_reference))) {
          char msg[256];
          snprintf(msg, sizeof(msg), "uninitialized record type: '%s'", lvname ? lvname : "?");
          push_sem_diag(EDG_SEM_PLAIN, "cppcoreguidelines-pro-type-member-init",
                        (uint32_t)lvline, lvcol, msg, "record");
          break;
        }
      }
    }

    /* cppcoreguidelines-init-variables: uninitialized scalar/pointer local */
    if (lv->init_kind == initk_none &&
        (lvt->kind == tk_integer || lvt->kind == tk_float ||
         (lvt->kind == tk_pointer && !lvt->variant.pointer.is_reference))) {
      char msg[512];
      snprintf(msg, sizeof(msg), "variable '%s' is not initialized",
               lvname ? lvname : "<unnamed>");
      push_sem_diag(EDG_SEM_INIT_VARIABLES, "cppcoreguidelines-init-variables",
                    (uint32_t)lvline, lvcol, msg, lvname);
    }

    /* bugprone-unused-local-non-trivial-variable */
    if ((lvt->kind == tk_class || lvt->kind == tk_struct) &&
        !tidy_trivially_copyable(lvt) &&
        !lv->source_corresp.maybe_unused &&
        !lv->used && !lv->address_taken &&
        lvname && lvname[0]) {
      char msg[512];
      snprintf(msg, sizeof(msg), "unused local non-trivial variable '%s'", lvname);
      push_sem_diag(EDG_SEM_UNUSED_LOCAL_NON_TRIVIAL,
                    "bugprone-unused-local-non-trivial-variable",
                    (uint32_t)lvline, lvcol, msg, lvname);
    }

    /* misc-const-correctness: initialized scalar local that is used, never mutated */
    if (lv->init_kind != initk_none && lv->used && !lv->address_taken &&
        !mutated_vars.count(lv) &&
        (lvt->kind == tk_integer || lvt->kind == tk_float) &&
        (f_get_type_qualifiers(lv->type, TRUE) & TQ_CONST) == 0 &&
        lvname && lvname[0]) {
      char msg[512];
      snprintf(msg, sizeof(msg),
               "variable '%s' of type can be declared 'const'", lvname);
      push_sem_diag(EDG_SEM_CONST_CORRECTNESS, "misc-const-correctness",
                    (uint32_t)lvline, lvcol, msg, lvname);
    }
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

  /* 1. modernize-use-override & bugprone-virtual-near-miss */
  if (rout->is_virtual && rout->overrides_base_member &&
      !rout->override && !rout->final) {
    push_sem_diag(EDG_SEM_USE_OVERRIDE, "modernize-use-override",
                  (uint32_t)line, col,
                  "annotate this function with 'override' or (rarely) 'final'",
                  rname);
  } else if (owner != NULL && !rout->is_virtual && rout->special_kind == sfk_none &&
             rname && rname[0]) {
    const char *near_base = find_base_virtual_near_miss(owner, rname);
    if (near_base != NULL) {
      char msg[512];
      snprintf(msg, sizeof(msg),
               "method '%s' has a similar name to base virtual method '%s'; did you mean to override it?",
               rname, near_base);
      push_sem_diag(EDG_SEM_VIRTUAL_NEAR_MISS, "bugprone-virtual-near-miss",
                    (uint32_t)line, col, msg, rname);
    }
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
      if (ret_base->kind != tk_void && !is_ref) {
        a_type_qualifier_set q = f_get_type_qualifiers(ret, /*top_level=*/TRUE);
        if ((q & TQ_CONST) != 0) {
          push_sem_diag(EDG_SEM_CONST_RETURN_TYPE, "readability-const-return-type",
                        (uint32_t)line, col,
                        "return type is 'const'-qualified at the top level, which may reduce code readability without improving const correctness",
                        rname);
        }
      }
    }
  }

  /* 3b. Wave 4 declaration-level semantic checks */
  /* performance-noexcept-move-constructor */
  if (owner != NULL && !rout->is_deleted && extra != NULL &&
      (rout->special_kind == sfk_constructor ||
       (rout->special_kind == sfk_operator && rout->variant.opname_kind == onk_assign))) {
    a_param_type_ptr fp = extra->param_type_list;
    if (fp != NULL && (fp->next == NULL || fp->next->has_default_arg)) {
      a_type_ptr pt = skip_typerefs(fp->type);
      if (pt && pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference &&
          skip_typerefs(pt->variant.pointer.type) == owner) {
        an_exception_specification_ptr esp = extra->exception_specification;
        if (esp == NULL || !esp->is_noexcept || esp->throw_any) {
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

  /* performance-noexcept-destructor */
  if (rout->special_kind == sfk_destructor && !rout->is_deleted && extra != NULL &&
      extra->exception_specification != NULL &&
      extra->exception_specification->throw_any &&
      !extra->exception_specification->compiler_generated) {
    push_sem_diag(EDG_SEM_NOEXCEPT_DTOR, "performance-noexcept-destructor",
                  (uint32_t)line, col,
                  "destructors should be marked noexcept", rname);
  }

  /* performance-noexcept-swap */
  if (rname && strcmp(rname, "swap") == 0 && !rout->is_deleted && extra != NULL) {
    an_exception_specification_ptr esp = extra->exception_specification;
    if (esp == NULL || !esp->is_noexcept || esp->throw_any) {
      push_sem_diag(EDG_SEM_NOEXCEPT_SWAP, "performance-noexcept-swap",
                    (uint32_t)line, col,
                    "swap functions should be marked noexcept", rname);
    }
  }

  /* misc-unconventional-assign-operator */
  if (owner != NULL && rout->special_kind == sfk_operator &&
      rout->variant.opname_kind == onk_assign && !rout->is_deleted) {
    a_type_ptr ret = fn_type->variant.routine.return_type;
    a_type_ptr ret_base = ret ? skip_typerefs(ret) : NULL;
    a_boolean ok_ret = FALSE;
    if (ret_base && ret_base->kind == tk_pointer &&
        ret_base->variant.pointer.is_reference &&
        !ret_base->variant.pointer.is_rvalue_reference &&
        skip_typerefs(ret_base->variant.pointer.type) == owner &&
        (f_get_type_qualifiers(ret_base->variant.pointer.type, TRUE) & TQ_CONST) == 0) {
      ok_ret = TRUE;
    }
    if (!ok_ret) {
      push_sem_diag(EDG_SEM_UNCONVENTIONAL_ASSIGN, "misc-unconventional-assign-operator",
                    (uint32_t)line, col,
                    "operator=() should return 'T&'", rname);
    }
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

  /* modernize-use-nodiscard: const non-void member function without [[nodiscard]] */
  if (owner != NULL && extra != NULL && extra->this_class != NULL &&
      rout->storage_class != sc_static && rout->special_kind == sfk_none &&
      !rout->is_virtual && !rout->has_nodiscard_attribute && !rout->is_deleted &&
      (extra->qualifiers & TQ_CONST) != 0) {
    a_type_ptr ret_t = skip_typerefs(fn_type->variant.routine.return_type);
    if (ret_t && ret_t->kind != tk_void) {
      a_boolean has_out_param = FALSE;
      for (a_param_type_ptr p = extra->param_type_list; p != NULL; p = p->next) {
        a_type_ptr pt = skip_typerefs(p->type);
        if (pt && pt->kind == tk_pointer) {
          if ((f_get_type_qualifiers(pt->variant.pointer.type, TRUE) & TQ_CONST) == 0) {
            has_out_param = TRUE;
            break;
          }
        }
      }
      if (!has_out_param) {
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "function '%s' should be marked [[nodiscard]]", rname ? rname : "method");
        push_sem_diag(EDG_SEM_USE_NODISCARD, "modernize-use-nodiscard",
                      (uint32_t)line, col, msg, rname);
      }
    }
  }

  /* 4 & 5 & 6+: Checks on function definitions (parameters, body, this usage, = default) */
  if (rout->defined &&
      rout->function_def_number != NULL_function_def_number &&
      !rout->is_defaulted && !rout->is_deleted) {
    a_scope_ptr fscope = scope_for_routine_or_null(rout);
    if (fscope != NULL) {
      /* bugprone-easily-swappable-parameters: adjacent parameters of identical type */
      {
        a_variable_ptr prev_p = NULL;
        for (a_variable_ptr p = fscope->variant.routine.parameters; p != NULL; p = p->next) {
          if (p->is_this_parameter || p->compiler_generated) continue;
          if (prev_p != NULL && prev_p->type != NULL && p->type != NULL) {
            const char *n1 = tidy_name(&prev_p->source_corresp);
            const char *n2 = tidy_name(&p->source_corresp);
            if (n1 && n1[0] && n2 && n2[0] &&
                skip_typerefs(prev_p->type) == skip_typerefs(p->type)) {
              a_line_number sline = 0;
              if (tidy_in_primary(&prev_p->source_corresp.decl_position, &sline)) {
                char msg[512];
                snprintf(msg, sizeof(msg),
                         "2 adjacent parameters of '%s' of similar type ('%s', '%s') are easily swapped by mistake",
                         rname ? rname : "function", n1, n2);
                push_sem_diag(EDG_SEM_SWAPPABLE_PARAMS,
                              "bugprone-easily-swappable-parameters",
                              (uint32_t)sline,
                              (uint32_t)prev_p->source_corresp.decl_position.column,
                              msg, n1);
              }
              break;
            }
          }
          prev_p = p;
        }
      }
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
        if (pname != NULL && pname[0] != '\0' &&
            !param->source_corresp.maybe_unused &&
            !param->used &&
            !param->source_corresp.referenced &&
            !param->address_taken) {
          char msg[512];
          snprintf(msg, sizeof(msg), "parameter '%s' is unused", pname);
          push_sem_diag(EDG_SEM_UNUSED_PARAM, "misc-unused-parameters",
                        (uint32_t)pline, pcol, msg, pname);
        }

        /* 5. performance-unnecessary-value-param */
        if (param->type != NULL) {
          a_type_ptr pt = skip_typerefs(param->type);
          if (pt != NULL && (pt->kind == tk_class || pt->kind == tk_struct)) {
            if (!tidy_trivially_copyable(pt)) {
              char msg[512];
              if (pname && pname[0]) {
                snprintf(msg, sizeof(msg),
                         "the parameter '%s' is copied for each invocation but only used as a const reference; consider making it a const reference",
                         pname);
              } else {
                snprintf(msg, sizeof(msg),
                         "non-trivial parameter is passed by value; consider passing by const reference");
              }
              push_sem_diag(EDG_SEM_UNNECESSARY_VALUE_PARAM,
                            "performance-unnecessary-value-param",
                            (uint32_t)pline, pcol, msg, pname);
            }
          }
          /* modernize-pass-by-value: constructor taking const T& of non-trivial class */
          if (rout->special_kind == sfk_constructor && pt != NULL &&
              pt->kind == tk_pointer && pt->variant.pointer.is_reference &&
              !pt->variant.pointer.is_rvalue_reference) {
            a_type_ptr ref_t = pt->variant.pointer.type;
            a_type_qualifier_set rq = f_get_type_qualifiers(ref_t, /*top_level=*/TRUE);
            a_type_ptr rbase = skip_typerefs(ref_t);
            if ((rq & TQ_CONST) != 0 && rbase != NULL &&
                (rbase->kind == tk_class || rbase->kind == tk_struct) &&
                rbase != owner && !tidy_trivially_copyable(rbase)) {
              push_sem_diag(EDG_SEM_PASS_BY_VALUE, "modernize-pass-by-value",
                            (uint32_t)pline, pcol,
                            "pass by value and use std::move", pname);
            }
          }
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
                      "use '= default' to define a trivial special member function",
                      rname);
      }

      tidy_check_wave6_ctor(rout, owner, fscope, (uint32_t)line, col);

      /* Walk statements & expressions first so g_body_uses_this / g_body_mutates_this / g_mutated_vars are exact */
      g_body_uses_this = FALSE;
      g_body_mutates_this = FALSE;
      g_curr_owner_class = owner;
      g_curr_routine = rout;
      std::unordered_set<const void *> mutated_vars;
      std::vector<a_variable_ptr> local_vars;
      g_mutated_vars = &mutated_vars;
      g_local_vars = &local_vars;
      if (fscope->assoc_block != NULL) {
        tidy_check_stmt(fscope->assoc_block);
      }
      g_local_vars = NULL;
      g_mutated_vars = NULL;
      g_curr_owner_class = NULL;
      g_curr_routine = NULL;

      /* Check local variables collected from stmk_decl statements */
      tidy_check_local_var_list(local_vars, mutated_vars);

      /* readability-convert-member-functions-to-static / make-member-function-const */
      a_boolean is_nonstatic_member = (owner != NULL && extra != NULL && extra->this_class != NULL &&
                                       rout->storage_class != sc_static);
      if (is_nonstatic_member && !g_body_uses_this &&
          !rout->is_virtual &&
          rout->special_kind == sfk_none && rname && rname[0] &&
          !is_empty_block_body(fscope->assoc_block)) {
        char msg[512];
        snprintf(msg, sizeof(msg), "method '%s' can be made static", rname);
        push_sem_diag(EDG_SEM_CONVERT_TO_STATIC,
                      "readability-convert-member-functions-to-static",
                      (uint32_t)line, col, msg, rname);
      } else if (is_nonstatic_member && g_body_uses_this && !g_body_mutates_this &&
                 !rout->is_virtual &&
                 rout->special_kind == sfk_none && rname && rname[0] &&
                 (extra->qualifiers & TQ_CONST) == 0 &&
                 !is_empty_block_body(fscope->assoc_block)) {
        /* readability-make-member-function-const */
        char msg[512];
        snprintf(msg, sizeof(msg), "method '%s' can be made const", rname);
        push_sem_diag(EDG_SEM_MAKE_MEMBER_CONST,
                      "readability-make-member-function-const",
                      (uint32_t)line, col, msg, rname);
      }
    }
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

  if (type->size > 1 && type->variant.integer.enum_info.constant_list != NULL) {
    a_boolean fits_8 = TRUE;
    int count = 0;
    for (a_constant_ptr c = type->variant.integer.enum_info.constant_list;
         c != NULL; c = c->next) {
      count++;
      if (c->kind == ck_integer) {
        a_host_large_integer v = 0;
        a_boolean err = FALSE;
        a_boolean is_sig = int_kind_is_signed[(int)c->type->variant.integer.int_kind];
        conv_integer_value_to_host_large_integer(&c->variant.integer_value, is_sig, &v, &err);
        if (err || v < -128 || v > 255) fits_8 = FALSE;
      } else {
        fits_8 = FALSE;
      }
    }
    if (count > 0 && fits_8) {
      char msg[512];
      snprintf(msg, sizeof(msg),
               "enum '%s' uses a larger base type (%lu bytes) than necessary for its value set; consider 'std::uint8_t' or 'std::int8_t'",
               ename ? ename : "<anonymous>", (unsigned long)type->size);
      push_sem_diag(EDG_SEM_ENUM_SIZE, "performance-enum-size",
                    (uint32_t)line, col, msg, ename);
    }
  }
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
  if (type->variant.class_struct_union.is_template_class &&
      !type->variant.class_struct_union.is_prototype_instantiation) {
    return;
  }
  if (g_visited->count(type)) return;
  g_visited->insert(type);
  if (!type->variant.class_struct_union.is_template_class) tidy_check_wave7_class(type);

  a_line_number line = 0;
  if (!tidy_in_primary(&type->source_corresp.decl_position, &line)) return;
  uint32_t col = (uint32_t)type->source_corresp.decl_position.column;
  const char *cname = tidy_name(&type->source_corresp);

  a_class_type_supplement_ptr supp = class_type_supp(type);
  if (supp == NULL) return;

  a_boolean has_virtual = FALSE;
  a_boolean has_virtual_dtor = FALSE;
  a_boolean dtor_is_protected = FALSE;
  a_boolean user_dtor = FALSE, user_copy_ctor = FALSE, user_copy_assign = FALSE;
  a_boolean user_move_ctor = FALSE, user_move_assign = FALSE;

  for (an_il_entity_list_entry_ptr entry = supp->member_declarations;
       entry != NULL; entry = entry->next) {
    switch (entry->entity.kind) {
      case iek_routine: {
        a_routine_ptr r = (a_routine_ptr)entry->entity.ptr;
        if (r && !r->compiler_generated) {
          if (r->is_virtual) has_virtual = TRUE;
          if (r->special_kind == sfk_destructor) {
            user_dtor = TRUE;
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
                    else user_copy_ctor = TRUE;
                  } else {
                    if (pt->variant.pointer.is_rvalue_reference) user_move_assign = TRUE;
                    else user_copy_assign = TRUE;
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
        if (type->kind == tk_class && f && !f->compiler_generated &&
            f->source_corresp.access == as_public) {
          a_line_number fline = 0;
          if (tidy_in_primary(&f->source_corresp.decl_position, &fline)) {
            const char *fname = tidy_name(&f->source_corresp);
            char msg[512];
            snprintf(msg, sizeof(msg),
                     "member variable '%s' has public visibility",
                     fname ? fname : "<unnamed>");
            push_sem_diag(EDG_SEM_NON_PRIVATE_MEMBER_VARS,
                          "misc-non-private-member-variables-in-classes",
                          (uint32_t)fline, (uint32_t)f->source_corresp.decl_position.column,
                          msg, fname);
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
  if (has_virtual && !has_virtual_dtor && !dtor_is_protected &&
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
  if (special_count > 0) {
    a_boolean rule_of_3 = user_dtor && user_copy_ctor && user_copy_assign;
    a_boolean rule_of_5 = rule_of_3 && user_move_ctor && user_move_assign;
    if (!rule_of_3 && !rule_of_5) {
      char msg[512];
      snprintf(msg, sizeof(msg),
               "class '%s' defines some special member functions but not all (Rule of 3/5)",
               cname ? cname : "<anonymous>");
      push_sem_diag(EDG_SEM_SPECIAL_MEMBER_FUNCTIONS,
                    "cppcoreguidelines-special-member-functions",
                    (uint32_t)line, col, msg, cname);
    }
  }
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
      tidy_check_static_object(gv);
    }
    for (a_variable_ptr gv = scope->variables; gv != NULL; gv = gv->next) {
      if (gv->compiler_generated || gv->storage_class == sc_extern) continue;
      if (gv->type == NULL) continue;
      a_type_qualifier_set gq = f_get_type_qualifiers(gv->type, /*top_level=*/TRUE);
      if ((gq & TQ_CONST) != 0) continue;
      a_line_number gline = 0;
      if (!tidy_in_primary(&gv->source_corresp.decl_position, &gline)) continue;
      const char *gname = tidy_name(&gv->source_corresp);
      char msg[512];
      snprintf(msg, sizeof(msg),
               "variable '%s' is non-const and globally accessible, consider making it const",
               gname ? gname : "<unnamed>");
      push_sem_diag(EDG_SEM_NON_CONST_GLOBAL,
                    "cppcoreguidelines-avoid-non-const-global-variables",
                    (uint32_t)gline, (uint32_t)gv->source_corresp.decl_position.column,
                    msg, gname);
    }
  }
  for (a_namespace_ptr ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias) continue;
    /* A namespace's position is its first opening, usually in a header, so it
       says nothing about the members; each of those is filtered by its own
       position. The standard library has none in the primary file. */
    const char *name = tidy_name(&ns->source_corresp);
    if (scope->kind == sck_file && name != NULL &&
        (strcmp(name, "std") == 0 || strcmp(name, "__gnu_cxx") == 0)) {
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

void back_end(void) {
  if (!g_semantic_active) return;
  std::unordered_set<const void *> visited;
  g_visited = &visited;
  tidy_check_scope(il_header.primary_scope);
  g_visited = NULL;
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
  g_columns.load(path);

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
                                     EdgSemanticDiag **out_diags, size_t *out_count) {
  static const int sigs[] = {SIGINT, SIGTERM, SIGXFSZ, SIGSEGV};
  struct sigaction saved[sizeof sigs / sizeof sigs[0]];
  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], NULL, &saved[i]);
  }

  g_diags = NULL;
  g_diag_count = 0;
  g_diag_cap = 0;
  g_semantic_active = 1;
  g_columns.load(argv[argc - 1]); /* the primary source file is last */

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
