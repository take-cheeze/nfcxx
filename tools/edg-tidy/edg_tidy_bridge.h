#ifndef EDG_TIDY_BRIDGE_H
#define EDG_TIDY_BRIDGE_H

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

typedef enum {
  EDG_SEM_USE_OVERRIDE = 1,
  EDG_SEM_EXPLICIT_CTOR = 2,
  EDG_SEM_CONST_RETURN_TYPE = 3,
  EDG_SEM_UNUSED_PARAM = 4,
  EDG_SEM_UNNECESSARY_VALUE_PARAM = 5,
  EDG_SEM_VIRTUAL_CLASS_DTOR = 6,
  EDG_SEM_SPECIAL_MEMBER_FUNCTIONS = 7,
  EDG_SEM_USE_EQUALS_DEFAULT = 8,
  EDG_SEM_CONVERT_TO_STATIC = 9,
  EDG_SEM_VIRTUAL_NEAR_MISS = 10,
  EDG_SEM_NON_PRIVATE_MEMBER_VARS = 11,
  EDG_SEM_ENUM_SIZE = 12,
  EDG_SEM_NARROWING_CONVERSION = 13,
  EDG_SEM_UNUSED_RETURN_VALUE = 14,
  EDG_SEM_MOVE_CONST_ARG = 15,
  EDG_SEM_SLICING = 16,
  EDG_SEM_PASS_BY_VALUE = 17,
  EDG_SEM_FOR_RANGE_COPY = 18,
  EDG_SEM_NO_AUTOMATIC_MOVE = 19,
  EDG_SEM_INTEGER_DIVISION = 20,
  EDG_SEM_SIGNED_CHAR_MISUSE = 21,
  EDG_SEM_IMPLICIT_WIDENING_MUL = 22,
  EDG_SEM_INFINITE_LOOP = 23,
  EDG_SEM_USE_EQUALS_DELETE = 24,
  EDG_SEM_MAKE_MEMBER_CONST = 25,
  EDG_SEM_UNUSED_USING_DECLS = 26,
  EDG_SEM_BOOL_PTR_IMPLICIT_CONV = 27,
  EDG_SEM_NON_CONST_GLOBAL = 28,
  EDG_SEM_INIT_VARIABLES = 29,
  EDG_SEM_UNDELEGATED_CTOR = 30,
  EDG_SEM_RETURN_CONST_REF_PARAM = 31,
  EDG_SEM_UNUSED_LOCAL_NON_TRIVIAL = 32,
  EDG_SEM_CONST_CORRECTNESS = 33,
  EDG_SEM_STATIC_THROUGH_INSTANCE = 34,
  EDG_SEM_UNNECESSARY_COPY_INIT = 35,
  EDG_SEM_RETURN_BRACED_INIT = 36,
  EDG_SEM_STRING_INT_ASSIGN = 37,
  EDG_SEM_NOEXCEPT_MOVE_CTOR = 38,
  EDG_SEM_NOEXCEPT_DTOR = 39,
  EDG_SEM_NOEXCEPT_SWAP = 40,
  EDG_SEM_NO_INT_TO_PTR = 41,
  EDG_SEM_UNCONVENTIONAL_ASSIGN = 42,
  EDG_SEM_NO_RECURSION = 43,
  EDG_SEM_THROW_VAL_CATCH_REF = 44,
  EDG_SEM_DEFAULT_ARGS_VIRTUAL = 45,
  EDG_SEM_SWAPPABLE_PARAMS = 46,
  EDG_SEM_USE_NODISCARD = 47,
  EDG_SEM_CONST_OR_REF_MEMBER = 48,
  EDG_SEM_PLAIN = 49          /* wave 6: identified by name alone */
} EdgSemanticCheckKind;

typedef struct {
  int check_kind;      /* EdgSemanticCheckKind */
  const char *check;   /* static check name string */
  uint32_t line;       /* 1-based line in its file */
  uint32_t col;        /* 1-based column in its file */
  int header;          /* -1 for the primary file, else an index into the
                          headers of edg_tidy_analyze_file.  An entry with a
                          NULL check says the analysis of that header crashed. */
  char *message;       /* heap-allocated diagnostic message */
  char *entity_name;   /* optional entity name (heap-allocated or NULL) */
} EdgSemanticDiag;

/* Tier 1: Lexes `path` using EDG's lexer in raw pp-token mode (no macro
   expansion, no #include traversal, no #if skipping). Returns 0 on success. */
int edg_tidy_lex_file(const char *path, int is_cpp, int is_cuda,
                      EdgRawToken **out_tokens, size_t *out_count);

void edg_tidy_free_tokens(EdgRawToken *tokens, size_t count);

/* Tier 2: Runs full EDG front end with `argc`/`argv` and collects semantic IL
   diagnostics for declarations/definitions in the primary source file and in
   the `headers` (absolute paths) that the translation unit reads.
   Returns EDG_MAIN exit status (0 on clean parse, non-zero if parse errors). */
int edg_tidy_analyze_file(int argc, char **argv,
                          const char *const *headers, size_t header_count,
                          EdgSemanticDiag **out_diags, size_t *out_count);

void edg_tidy_free_diags(EdgSemanticDiag *diags, size_t count);

/* CheckOptions, for checks in the EDG tree (defined in config.cc). The string
   form returns NULL when the option is not set. */
const char *edg_tidy_option(const char *check, const char *name);
int edg_tidy_option_exact(const char *name, const char *option, int def);
long long edg_tidy_option_int(const char *check, const char *name, long long def);
int edg_tidy_option_bool(const char *check, const char *name, int def);
/* Regex search, for option values (the EDG tree is built without exceptions). */
int edg_tidy_regex_found(const char *pattern, const char *text);

#ifdef __cplusplus
}
#endif

/* False under -fno-threadsafe-statics. */
extern bool edg_tidy_threadsafe_statics;

#endif /* EDG_TIDY_BRIDGE_H */
