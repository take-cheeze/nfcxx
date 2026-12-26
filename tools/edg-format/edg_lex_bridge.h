#ifndef EDG_FORMAT_LEX_BRIDGE_H
#define EDG_FORMAT_LEX_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  EDG_TOK_UNKNOWN = 0,
  EDG_TOK_EOF,
  EDG_TOK_NEWLINE,
  EDG_TOK_IDENTIFIER,
  EDG_TOK_NUMBER,
  EDG_TOK_STRING,
  EDG_TOK_CHAR,
  EDG_TOK_HEADER_NAME,
  EDG_TOK_SHARP,       /* # */
  EDG_TOK_PASTE,       /* ## */
  EDG_TOK_LPAREN,      /* ( */
  EDG_TOK_RPAREN,      /* ) */
  EDG_TOK_LBRACKET,    /* [ */
  EDG_TOK_RBRACKET,    /* ] */
  EDG_TOK_LBRACE,      /* { */
  EDG_TOK_RBRACE,      /* } */
  EDG_TOK_SEMI,        /* ; */
  EDG_TOK_COMMA,       /* , */
  EDG_TOK_COLON,       /* : */
  EDG_TOK_COLON_COLON, /* :: */
  EDG_TOK_QUESTION,    /* ? */
  EDG_TOK_DOT,         /* . */
  EDG_TOK_DOT_STAR,    /* .* */
  EDG_TOK_ARROW,       /* -> */
  EDG_TOK_ARROW_STAR,  /* ->* */
  EDG_TOK_ELLIPSIS,    /* ... */
  EDG_TOK_TILDE,       /* ~ */
  EDG_TOK_EXCLAIM,     /* ! */
  EDG_TOK_PLUS,        /* + */
  EDG_TOK_MINUS,       /* - */
  EDG_TOK_PLUS_PLUS,   /* ++ */
  EDG_TOK_MINUS_MINUS, /* -- */
  EDG_TOK_STAR,        /* * */
  EDG_TOK_SLASH,       /* / */
  EDG_TOK_PERCENT,     /* % */
  EDG_TOK_AMP,         /* & */
  EDG_TOK_AMP_AMP,     /* && */
  EDG_TOK_PIPE,        /* | */
  EDG_TOK_PIPE_PIPE,   /* || */
  EDG_TOK_CARET,       /* ^ */
  EDG_TOK_CARET_CARET, /* ^^ (C++26 reflection) */
  EDG_TOK_LSPLICE,     /* [: (C++26 reflection) */
  EDG_TOK_RSPLICE,     /* :] (C++26 reflection) */
  EDG_TOK_LT,          /* < */
  EDG_TOK_GT,          /* > */
  EDG_TOK_LE,          /* <= */
  EDG_TOK_GE,          /* >= */
  EDG_TOK_LT_LT,       /* << */
  EDG_TOK_GT_GT,       /* >> */
  EDG_TOK_SPACESHIP,   /* <=> */
  EDG_TOK_EQ_EQ,       /* == */
  EDG_TOK_EXCLAIM_EQ,  /* != */
  EDG_TOK_ASSIGN,      /* = */
  EDG_TOK_ASSIGN_OP,   /* += -= *= /= %= &= |= ^= <<= >>= */
  EDG_TOK_CUDA_OPEN,   /* <<< */
  EDG_TOK_CUDA_CLOSE,  /* >>> */
  EDG_TOK_BACKSLASH,   /* \ */
  EDG_TOK_ERROR
} EdgRawTokKind;

typedef struct {
  int kind;
  uint32_t line; /* 1-based physical line */
  uint32_t col;  /* 1-based physical column */
  char *text;    /* NUL-terminated copy of token text */
  uint32_t len;
} EdgRawToken;

/* Lexes `path` using EDG's lexer in raw pp-token mode (no macro expansion,
   no #include traversal, no #if skipping). Returns 0 on success. */
int edg_format_lex_file(const char *path, int is_cpp, int is_cuda,
                        EdgRawToken **out_tokens, size_t *out_count);

void edg_format_free_tokens(EdgRawToken *tokens, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* EDG_FORMAT_LEX_BRIDGE_H */
