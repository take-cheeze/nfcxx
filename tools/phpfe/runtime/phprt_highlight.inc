/* highlight_file, highlight_string, show_source and php_strip_whitespace: a PHP lexer that splits source as php's
 * (Zend/zend_language_scanner.l) does where it matters to those functions, and the two printers over its tokens
 * (Zend/zend_highlight.c). Included by phprt.c before phprt_builtins_sys.inc, which has the builtins.
 *
 * The highlighter colours a token by its kind: inline HTML, comments, strings (a quoted string, the text of an
 * interpolated one or of a heredoc, and the '"' around it) and php's "default" (the open and close tags, the magic
 * constants, and every token with a value: names, variables, numbers) each have their colour; the tokens without a
 * value (keywords, operators, punctuation, casts, the heredoc markers, '`') have the keyword colour; whitespace keeps
 * the colour before it. */

enum { HL_HTML, HL_COMMENT, HL_DEFAULT, HL_STRING, HL_KEYWORD, HL_WS, HL_DOC_COMMENT, HL_END_HEREDOC };

typedef struct {
  const char *s;
  int64_t n, i;
  int short_tags;
  /* the states the scanner nests: scripting, in a "..." / `...` / heredoc, in {$ or ${ } inside one */
  int st[64];
  int depth[64]; /* braces open in that scripting state */
  int nst;
  const char *label; /* the open heredoc's */
  int64_t label_len;
  int nowdoc;
  int after_arrow; /* -> just seen: a name is a property's, never a keyword */
} HlLex;

enum { HS_HTML, HS_PHP, HS_DQ, HS_BT, HS_HEREDOC, HS_VAR_OFFSET };

static int hl_label_start(int c) { return isalpha(c) || c == '_' || c >= 0x80; }
static int hl_label_char(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

static int64_t hl_label_end(const HlLex *L, int64_t i) {
  while (i < L->n && hl_label_char((unsigned char)L->s[i])) i++;
  return i;
}

static int hl_word_is(const char *p, int64_t n, const char *w) {
  return (int64_t)strlen(w) == n && strncasecmp(p, w, (size_t)n) == 0;
}

static int hl_keyword(const char *p, int64_t n) {
  static const char *const kw[] = {
      "abstract", "and",        "array",      "as",           "break",          "callable",  "case",
      "catch",    "class",      "clone",      "const",        "continue",       "declare",   "default",
      "die",      "do",         "echo",       "else",         "elseif",         "empty",     "enddeclare",
      "endfor",   "endforeach", "endif",      "endswitch",    "endwhile",       "eval",      "exit",
      "extends",  "final",      "finally",    "fn",           "for",            "foreach",   "function",
      "global",   "goto",       "if",         "implements",   "include",        "include_once",
      "instanceof", "insteadof", "interface", "isset",        "list",           "match",     "namespace",
      "new",      "or",         "print",      "private",      "protected",      "public",    "readonly",
      "require",  "require_once", "return",   "static",       "switch",         "throw",     "trait",
      "try",      "unset",      "use",        "var",          "while",          "xor",       "yield",
      "__halt_compiler",
  };
  for (size_t k = 0; k < sizeof kw / sizeof kw[0]; k++)
    if (hl_word_is(p, n, kw[k])) return 1;
  return 0;
}

static int hl_magic(const char *p, int64_t n) {
  static const char *const m[] = {"__CLASS__", "__TRAIT__", "__FUNCTION__", "__METHOD__", "__LINE__",
                                  "__FILE__",  "__DIR__",   "__NAMESPACE__"};
  for (size_t k = 0; k < sizeof m / sizeof m[0]; k++)
    if (hl_word_is(p, n, m[k])) return 1;
  return 0;
}

static int64_t hl_ws_end(const HlLex *L, int64_t i) {
  while (i < L->n && strchr(" \t\r\n", L->s[i]) && L->s[i]) i++;
  return i;
}

/* whitespace and comments, as {WHITESPACE_OR_COMMENTS} */
static int64_t hl_ws_comments_end(const HlLex *L, int64_t i) {
  for (;;) {
    int64_t j = hl_ws_end(L, i);
    if (j + 1 < L->n && L->s[j] == '/' && L->s[j + 1] == '*') {
      const char *e = memmem(L->s + j + 2, (size_t)(L->n - j - 2), "*/", 2);
      if (!e) return L->n;
      i = e - L->s + 2;
    } else if (j < L->n && (L->s[j] == '#' || (j + 1 < L->n && L->s[j] == '/' && L->s[j + 1] == '/')) &&
               !(L->s[j] == '#' && j + 1 < L->n && L->s[j + 1] == '[')) {
      while (j < L->n && L->s[j] != '\n' && L->s[j] != '\r' && !(L->s[j] == '?' && j + 1 < L->n && L->s[j + 1] == '>'))
        j++;
      i = j;
    } else {
      return j;
    }
  }
}

/* the end of an open tag at I, or -1 */
static int64_t hl_open_tag(const HlLex *L, int64_t i) {
  if (i + 1 >= L->n || L->s[i] != '<' || L->s[i + 1] != '?') return -1;
  if (i + 2 < L->n && L->s[i + 2] == '=') return i + 3;
  if (i + 4 < L->n && !strncasecmp(L->s + i + 2, "php", 3)) {
    int64_t j = i + 5;
    if (j == L->n) return j;
    if (L->s[j] == '\r' && j + 1 < L->n && L->s[j + 1] == '\n') return j + 2;
    if (strchr(" \t\r\n", L->s[j]) && L->s[j]) return j + 1;
  }
  if (i + 5 == L->n && !strncasecmp(L->s + i + 2, "php", 3)) return L->n;
  return L->short_tags ? i + 2 : -1;
}

/* a heredoc's closing label at I (after a newline or at the body's start): the end of the label, or -1 */
static int64_t hl_heredoc_close(const HlLex *L, int64_t i) {
  while (i < L->n && (L->s[i] == ' ' || L->s[i] == '\t')) i++;
  if (L->n - i < L->label_len || memcmp(L->s + i, L->label, (size_t)L->label_len)) return -1;
  int64_t e = i + L->label_len;
  if (e < L->n && hl_label_char((unsigned char)L->s[e])) return -1;
  return e;
}

static void hl_push(HlLex *L, int st) {
  if (L->nst < 63) L->nst++;
  L->st[L->nst] = st;
  L->depth[L->nst] = 0;
}

/* in a "...", `...` or heredoc: does an interpolation start at I? */
static int hl_interp_at(const HlLex *L, int64_t i) {
  if (i + 1 >= L->n) return 0;
  if (L->s[i] == '$') return hl_label_start((unsigned char)L->s[i + 1]) || L->s[i + 1] == '{';
  return L->s[i] == '{' && L->s[i + 1] == '$';
}

/* The next token: its kind (HL_*) and its end in *END; -1 at the end of the source. */
static int hl_next(HlLex *L, int64_t *end) {
  const char *s = L->s;
  int64_t i = L->i, n = L->n;
  if (i >= n) return -1;
  int st = L->st[L->nst];
  if (st == HS_HTML) {
    int64_t e = hl_open_tag(L, i);
    if (e >= 0) {
      *end = e;
      hl_push(L, HS_PHP);
      return HL_DEFAULT;
    }
    int64_t j = i;
    while (j < n && hl_open_tag(L, j) < 0) j++;
    *end = j;
    return HL_HTML;
  }
  if (st == HS_DQ || st == HS_BT || st == HS_HEREDOC) {
    char close = st == HS_DQ ? '"' : '`';
    if (st == HS_HEREDOC && (i == 0 || s[i - 1] == '\n' || s[i - 1] == '\r')) {
      int64_t e = hl_heredoc_close(L, i);
      if (e >= 0) {
        *end = e;
        L->nst--;
        return HL_END_HEREDOC;
      }
    }
    if (st != HS_HEREDOC && s[i] == close) {
      *end = i + 1;
      L->nst--;
      return st == HS_DQ ? HL_STRING : HL_KEYWORD;
    }
    if (!(st == HS_HEREDOC && L->nowdoc) && hl_interp_at(L, i)) {
      if (s[i] == '{') { /* {$ : the "{" token, then scripting up to its "}" */
        *end = i + 1;
        hl_push(L, HS_PHP);
        L->depth[L->nst] = 1;
        return HL_KEYWORD;
      }
      if (s[i + 1] == '{') { /* ${name} or ${expr} */
        *end = i + 2;
        int64_t e = hl_label_end(L, i + 2);
        hl_push(L, HS_PHP);
        L->depth[L->nst] = 1;
        if (e > i + 2 && e < n && (s[e] == '[' || s[e] == '}')) L->after_arrow = 2; /* the name is T_STRING_VARNAME */
        return HL_KEYWORD;
      }
      int64_t e = hl_label_end(L, i + 1);
      *end = e;
      if (e < n && s[e] == '[') {
        hl_push(L, HS_VAR_OFFSET);
      } else if (e + 2 < n && s[e] == '-' && s[e + 1] == '>' && hl_label_start((unsigned char)s[e + 2])) {
        hl_push(L, HS_VAR_OFFSET);
        L->depth[L->nst] = -2;
      } else if (e + 3 < n && s[e] == '?' && s[e + 1] == '-' && s[e + 2] == '>' &&
                 hl_label_start((unsigned char)s[e + 3])) {
        hl_push(L, HS_VAR_OFFSET);
        L->depth[L->nst] = -3;
      }
      return HL_DEFAULT;
    }
    /* text up to the next interpolation, the close, or (heredoc) a line that may close it */
    int64_t j = i;
    while (j < n) {
      if (st == HS_HEREDOC) {
        if (j > i && (s[j - 1] == '\n' || (s[j - 1] == '\r' && s[j] != '\n')) && hl_heredoc_close(L, j) >= 0) break;
        if (!L->nowdoc && s[j] == '\\' && j + 1 < n) {
          j += 2;
          continue;
        }
        if (!L->nowdoc && hl_interp_at(L, j)) break;
        j++;
        continue;
      }
      if (s[j] == '\\' && j + 1 < n) {
        j += 2;
        continue;
      }
      if (s[j] == close || hl_interp_at(L, j)) break;
      j++;
    }
    if (j == i) j = i + 1;
    *end = j > n ? n : j;
    return HL_STRING;
  }
  if (st == HS_VAR_OFFSET) {
    int kind = L->depth[L->nst];
    if (kind < -1) { /* "$a->name": the arrow (-2: ->, -3: ?->), then the name (-1) */
      *end = i - kind;
      L->depth[L->nst] = -1;
      return HL_KEYWORD;
    }
    if (kind == -1) {
      *end = hl_label_end(L, i);
      L->nst--;
      return HL_DEFAULT;
    }
    if (s[i] == '[') {
      *end = i + 1;
      return HL_KEYWORD;
    }
    if (s[i] == ']') {
      *end = i + 1;
      L->nst--;
      return HL_KEYWORD;
    }
    if (s[i] == '$' && i + 1 < n && hl_label_start((unsigned char)s[i + 1])) {
      *end = hl_label_end(L, i + 1);
      return HL_DEFAULT;
    }
    if (isdigit((unsigned char)s[i])) {
      int64_t j = i;
      while (j < n && isalnum((unsigned char)s[j])) j++;
      *end = j;
      return HL_DEFAULT;
    }
    if (hl_label_start((unsigned char)s[i])) {
      *end = hl_label_end(L, i);
      return HL_DEFAULT;
    }
    *end = i + 1;
    if (s[i] == '-') return HL_KEYWORD; /* "$a[-1]" */
    L->nst--; /* anything else ends the offset: back in the string */
    return HL_STRING;
  }
  /* scripting */
  char c = s[i];
  if (strchr(" \t\r\n", c) && c) {
    *end = hl_ws_end(L, i);
    return HL_WS;
  }
  int arrow = L->after_arrow;
  L->after_arrow = 0;
  if (c == '?' && i + 1 < n && s[i + 1] == '>' && L->nst == 1) {
    int64_t e = i + 2;
    if (e < n && s[e] == '\n') e++;
    else if (e < n && s[e] == '\r') e += (e + 1 < n && s[e + 1] == '\n') ? 2 : 1;
    *end = e;
    L->nst--;
    return HL_DEFAULT;
  }
  if (c == '#' || (c == '/' && i + 1 < n && s[i + 1] == '/')) {
    if (c == '#' && i + 1 < n && s[i + 1] == '[') {
      *end = i + 2;
      return HL_KEYWORD;
    }
    int64_t j = i;
    while (j < n && s[j] != '\n' && s[j] != '\r' && !(s[j] == '?' && j + 1 < n && s[j + 1] == '>')) j++;
    *end = j;
    return HL_COMMENT;
  }
  if (c == '/' && i + 1 < n && s[i + 1] == '*') {
    const char *e = i + 2 < n ? memmem(s + i + 2, (size_t)(n - i - 2), "*/", 2) : NULL;
    *end = e ? e - s + 2 : n;
    return i + 2 < n && s[i + 2] == '*' && i + 3 < n && strchr(" \t\r\n", s[i + 3]) && s[i + 3] ? HL_DOC_COMMENT
                                                                                                  : HL_COMMENT;
  }
  if (c == '$' && i + 1 < n && hl_label_start((unsigned char)s[i + 1])) {
    *end = hl_label_end(L, i + 1);
    return HL_DEFAULT;
  }
  if (c == '\'' || ((c == 'b' || c == 'B') && i + 1 < n && s[i + 1] == '\'')) {
    int64_t j = i + (c == '\'' ? 1 : 2);
    while (j < n && s[j] != '\'') j += s[j] == '\\' && j + 1 < n ? 2 : 1;
    *end = j < n ? j + 1 : n;
    return HL_STRING;
  }
  if (c == '"' || ((c == 'b' || c == 'B') && i + 1 < n && s[i + 1] == '"')) {
    *end = i + (c == '"' ? 1 : 2);
    hl_push(L, HS_DQ);
    return HL_STRING;
  }
  if (c == '`') {
    *end = i + 1;
    hl_push(L, HS_BT);
    return HL_KEYWORD;
  }
  if (c == '<' && i + 2 < n && s[i + 1] == '<' && s[i + 2] == '<') { /* <<<LABEL, <<<"LABEL", <<<'LABEL' */
    int64_t j = i + 3;
    while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
    char q = j < n && (s[j] == '"' || s[j] == '\'') ? s[j] : 0;
    if (q) j++;
    if (j < n && hl_label_start((unsigned char)s[j])) {
      int64_t ls = j, le = hl_label_end(L, j);
      j = le;
      if (q && j < n && s[j] == q) j++;
      else if (q) j = -1;
      if (j >= 0 && j < n && (s[j] == '\n' || s[j] == '\r')) {
        j += s[j] == '\r' && j + 1 < n && s[j + 1] == '\n' ? 2 : 1;
        *end = j;
        L->label = s + ls;
        L->label_len = le - ls;
        L->nowdoc = q == '\'';
        hl_push(L, HS_HEREDOC);
        return HL_KEYWORD;
      }
    }
  }
  if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) {
    int64_t j = i;
    if (c == '0' && i + 1 < n && strchr("xXbBoO", s[i + 1]) && s[i + 1]) {
      j = i + 2;
      while (j < n && (isxdigit((unsigned char)s[j]) || s[j] == '_')) j++;
    } else {
      while (j < n && (isdigit((unsigned char)s[j]) || s[j] == '_')) j++;
      if (j < n && s[j] == '.' && !(j + 1 < n && s[j + 1] == '.')) {
        j++;
        while (j < n && (isdigit((unsigned char)s[j]) || s[j] == '_')) j++;
      }
      if (j < n && (s[j] == 'e' || s[j] == 'E')) {
        int64_t k = j + 1;
        if (k < n && (s[k] == '+' || s[k] == '-')) k++;
        if (k < n && isdigit((unsigned char)s[k])) {
          j = k;
          while (j < n && (isdigit((unsigned char)s[j]) || s[j] == '_')) j++;
        }
      }
    }
    *end = j;
    return HL_DEFAULT;
  }
  if (hl_label_start((unsigned char)c) || (c == '\\' && i + 1 < n && hl_label_start((unsigned char)s[i + 1]))) {
    int64_t j = c == '\\' ? i + 1 : i;
    int64_t e = hl_label_end(L, j);
    int qualified = c == '\\';
    while (e + 1 < n && s[e] == '\\' && hl_label_start((unsigned char)s[e + 1])) {
      e = hl_label_end(L, e + 1);
      qualified = 1;
    }
    *end = e;
    if (qualified || arrow == 1 || arrow == 2) return HL_DEFAULT;
    int64_t wn = e - i;
    if (hl_magic(s + i, wn)) return HL_DEFAULT;
    if (hl_word_is(s + i, wn, "yield")) { /* yield from */
      int64_t k = hl_ws_comments_end(L, e);
      if (k > e && n - k >= 4 && !strncasecmp(s + k, "from", 4) && (k + 4 == n || !hl_label_char((unsigned char)s[k + 4])))
        *end = k + 4;
      return HL_KEYWORD;
    }
    if (hl_word_is(s + i, wn, "enum")) {
      int64_t k = hl_ws_comments_end(L, e);
      if (k == e || k >= n || !hl_label_start((unsigned char)s[k])) return HL_DEFAULT;
      int64_t ke = hl_label_end(L, k);
      if (hl_word_is(s + k, ke - k, "extends") || hl_word_is(s + k, ke - k, "implements")) return HL_DEFAULT;
      return HL_KEYWORD;
    }
    return hl_keyword(s + i, wn) ? HL_KEYWORD : HL_DEFAULT;
  }
  if (c == '(') { /* a cast */
    int64_t j = i + 1;
    while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
    int64_t w = j;
    while (j < n && isalpha((unsigned char)s[j])) j++;
    static const char *const casts[] = {"int",    "integer", "bool",   "boolean", "float", "double", "real",
                                        "string", "binary",  "array",  "object",  "unset"};
    int is_cast = 0;
    for (size_t k = 0; k < sizeof casts / sizeof casts[0]; k++)
      if (hl_word_is(s + w, j - w, casts[k])) is_cast = 1;
    while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
    if (is_cast && j < n && s[j] == ')') {
      *end = j + 1;
      return HL_KEYWORD;
    }
  }
  if (c == '-' && i + 1 < n && s[i + 1] == '>') {
    *end = i + 2;
    L->after_arrow = 1;
    return HL_KEYWORD;
  }
  if (c == '?' && i + 2 < n && s[i + 1] == '-' && s[i + 2] == '>') {
    *end = i + 3;
    L->after_arrow = 1;
    return HL_KEYWORD;
  }
  if (c == '{' && L->nst > 1) L->depth[L->nst]++;
  if (c == '}' && L->nst > 1 && --L->depth[L->nst] == 0) L->nst--; /* the end of {$ or ${ in a string */
  *end = i + 1;
  return HL_KEYWORD;
}

/* scanning goes on past whitespace and comments after ->: the name after them is still a property */
static int hl_scan(HlLex *L, int64_t *end) {
  int arrow = L->after_arrow;
  int k = hl_next(L, end);
  if ((k == HL_WS || k == HL_COMMENT || k == HL_DOC_COMMENT) && arrow == 1 && L->st[L->nst] == HS_PHP)
    L->after_arrow = 1;
  return k;
}

static void hl_html_puts(Buf *o, const char *p, int64_t n) {
  int64_t a = 0;
  for (int64_t k = 0; k < n; k++) {
    const char *rep = p[k] == '<' ? "&lt;" : p[k] == '>' ? "&gt;" : p[k] == '&' ? "&amp;" : p[k] == '\t' ? "    " : NULL;
    if (!rep) continue;
    buf_put(o, p + a, k - a);
    buf_put(o, rep, (int64_t)strlen(rep));
    a = k + 1;
  }
  buf_put(o, p + a, n - a);
}

/* zend_highlight: COLORS are html, comment, default, string, keyword */
static void php_highlight(Buf *o, const char *s, int64_t n, int short_tags, const char *const colors[5]) {
  HlLex L = {.s = s, .n = n, .short_tags = short_tags};
  L.st[0] = HS_HTML;
  char t[128];
  snprintf(t, sizeof t, "<pre><code style=\"color: %s\">", colors[HL_HTML]);
  buf_put(o, t, (int64_t)strlen(t));
  int last = HL_HTML;
  int64_t end;
  int k;
  while ((k = hl_scan(&L, &end)) >= 0) {
    if (end <= L.i) end = L.i + 1; /* never stuck */
    if (k != HL_WS) {
      int next = k == HL_DOC_COMMENT ? HL_COMMENT : k == HL_END_HEREDOC ? HL_KEYWORD : k;
      if (next != last) {
        if (last != HL_HTML) buf_put(o, "</span>", 7);
        last = next;
        if (last != HL_HTML) {
          snprintf(t, sizeof t, "<span style=\"color: %s\">", colors[last]);
          buf_put(o, t, (int64_t)strlen(t));
        }
      }
    }
    hl_html_puts(o, s + L.i, end - L.i);
    L.i = end;
  }
  if (last != HL_HTML) buf_put(o, "</span>", 7);
  buf_put(o, "</code></pre>", 13);
}

/* zend_strip: no comments, a space for each run of whitespace */
static void php_strip(Buf *o, const char *s, int64_t n, int short_tags) {
  HlLex L = {.s = s, .n = n, .short_tags = short_tags};
  L.st[0] = HS_HTML;
  int prev_space = 0;
  int64_t end;
  int k;
  while ((k = hl_scan(&L, &end)) >= 0) {
    if (end <= L.i) end = L.i + 1;
    int64_t a = L.i;
    L.i = end;
    if (k == HL_WS) {
      if (!prev_space) buf_put(o, " ", 1);
      prev_space = 1;
      continue;
    }
    if (k == HL_COMMENT || k == HL_DOC_COMMENT) continue;
    buf_put(o, s + a, end - a);
    if (k == HL_END_HEREDOC) { /* the character after it (a newline or ;) unless whitespace, then a newline */
      int k2 = hl_scan(&L, &end);
      if (k2 >= 0) {
        if (end <= L.i) end = L.i + 1;
        if (k2 != HL_WS) buf_put(o, s + L.i, end - L.i);
        L.i = end;
      }
      buf_put(o, "\n", 1);
      prev_space = 1;
      continue;
    }
    prev_space = 0;
  }
}

/* a file's first line when it is "#!...", which php skips in files (not in highlight_string's string) */
static int64_t hl_shebang(const char *s, int64_t n) {
  if (n < 2 || s[0] != '#' || s[1] != '!') return 0;
  const char *e = memchr(s, '\n', (size_t)n);
  return e ? e - s + 1 : n;
}
