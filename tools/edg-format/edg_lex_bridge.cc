/*
edg_lex_bridge.cc -- EDG lexer bridge for edg-format.

Linked into libedgformat-fe.a with EDG_MAIN=edg_format_edg_main and with
preproc.c's cpp_driver() replaced by our edg_format_cpp_driver().

When edg_format_lex_file() invokes EDG_MAIN with -E (do_preprocessing_only),
EDG initializes its lexer and calls cpp_driver() -> edg_format_cpp_driver().
We configure get_token() with:
  fetch_pp_tokens = TRUE
  expand_macros = FALSE
  in_preprocessing_directive = TRUE
  treat_newline_as_token = TRUE
so EDG lexes every C/C++26/CUDA/GNU token accurately without expanding macros,
following #includes, or skipping #if 0 branches.
*/

#include "basic_hdrs.h"
#include "fe_common.h"
#include "lexical.h"
#include "preproc.h"
#include "src_seq.h"

#include "edg_lex_bridge.h"
#include "edg_utf8_column.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

BEGIN_EDG_NAMESPACE
int EDG_MAIN(int argc, char *argv[]);
END_EDG_NAMESPACE
USING_NAMESPACE_EDG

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

    /* If we just saw `#` followed by `include` / `include_next` / `import` at
       the start of a line, enable header-name scanning for the next token. */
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

END_EDG_NAMESPACE

extern "C" int edg_format_lex_file(const char *path, int is_cpp, int is_cuda,
                                   EdgRawToken **out_tokens, size_t *out_count) {
  static const int sigs[] = {SIGINT, SIGTERM, SIGXFSZ, SIGSEGV};
  struct sigaction saved[sizeof sigs / sizeof sigs[0]];
  for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
    sigaction(sigs[i], NULL, &saved[i]);
  }

  g_tokens = NULL;
  g_token_count = 0;
  g_token_cap = 0;
  g_columns.load(path);

  /* Build minimal argv for EDG_MAIN in preprocess-only mode. */
  const char *argv_buf[16];
  int argc = 0;
  argv_buf[argc++] = "edg-format";
  argv_buf[argc++] = "-E";
  argv_buf[argc++] = "-w"; /* suppress warnings during raw lex */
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

  /* Silence EDG's preprocessing stdout while keeping stderr for catastrophic errors. */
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

extern "C" void edg_format_free_tokens(EdgRawToken *tokens, size_t count) {
  if (!tokens) return;
  for (size_t i = 0; i < count; i++) {
    free(tokens[i].text);
  }
  free(tokens);
}
