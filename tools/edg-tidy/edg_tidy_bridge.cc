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

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <unordered_set>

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
  t->col = col;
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
  d->col = col;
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

static const char *tidy_name(a_source_correspondence *corr) {
  if (corr == NULL) return NULL;
  if (corr->name_has_been_mangled && corr->unmangled_name_or_mangled_encoding != NULL) {
    return corr->unmangled_name_or_mangled_encoding;
  }
  return corr->name;
}

static void tidy_check_routine(a_routine_ptr rout, a_type_ptr owner) {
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

  /* 1. modernize-use-override */
  if (rout->is_virtual && rout->overrides_base_member &&
      !rout->override && !rout->final) {
    push_sem_diag(EDG_SEM_USE_OVERRIDE, "modernize-use-override",
                  (uint32_t)line, col,
                  "annotate this function with 'override' or (rarely) 'final'",
                  rname);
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

  /* 4 & 5: Checks on function definitions (parameters) */
  if (rout->defined &&
      rout->function_def_number != NULL_function_def_number &&
      !rout->is_defaulted && !rout->is_deleted) {
    a_scope_ptr fscope = scope_for_routine_or_null(rout);
    if (fscope != NULL) {
      for (a_variable_ptr param = fscope->variant.routine.parameters;
           param != NULL; param = param->next) {
        if (param->compiler_generated) continue;
        a_line_number pline = 0;
        if (!tidy_in_primary(&param->source_corresp.decl_position, &pline)) continue;
        uint32_t pcol = (uint32_t)param->source_corresp.decl_position.column;
        const char *pname = tidy_name(&param->source_corresp);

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
            if (!is_trivially_copyable_type(pt)) {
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
        }
      }
    }
  }
}

static void tidy_check_type(a_type_ptr type) {
  if (type == NULL) return;
  if (type->kind != tk_class && type->kind != tk_struct && type->kind != tk_union) return;
  if (type->variant.class_struct_union.is_template_class &&
      !type->variant.class_struct_union.is_prototype_instantiation) {
    return;
  }
  if (g_visited->count(type)) return;
  g_visited->insert(type);

  a_line_number line = 0;
  if (!tidy_in_primary(&type->source_corresp.decl_position, &line)) return;

  a_class_type_supplement_ptr supp = class_type_supp(type);
  if (supp == NULL) return;
  for (an_il_entity_list_entry_ptr entry = supp->member_declarations;
       entry != NULL; entry = entry->next) {
    switch (entry->entity.kind) {
      case iek_routine:
        tidy_check_routine((a_routine_ptr)entry->entity.ptr, type);
        break;
      case iek_type:
        tidy_check_type((a_type_ptr)entry->entity.ptr);
        break;
      default:
        break;
    }
  }
}

static void tidy_check_scope(a_scope_ptr scope) {
  if (scope == NULL) return;
  for (a_namespace_ptr ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias) continue;
    a_line_number line = 0;
    if (tidy_in_primary(&ns->source_corresp.decl_position, &line) &&
        ns->variant.assoc_scope != NULL) {
      tidy_check_scope(ns->variant.assoc_scope);
    }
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
