#include "token.h"

#include <cctype>
#include <unordered_set>

namespace edgfmt {

bool is_type_keyword(const std::string &s) {
  static const std::unordered_set<std::string> kTypes = {
      "void",       "bool",      "char",      "char8_t",   "char16_t",  "char32_t",
      "wchar_t",    "short",     "int",       "long",      "float",     "double",
      "signed",     "unsigned",  "auto",      "const",     "volatile",  "mutable",
      "restrict",   "__restrict","__restrict__","static",  "extern",    "inline",
      "virtual",    "explicit",  "constexpr", "consteval", "constinit", "thread_local",
      "register",   "typedef",   "typename",  "struct",    "class",     "union",
      "enum",       "decltype",  "typeof",    "__typeof__", "_Bool",    "_Complex",
      "_Atomic",    "__int128",  "size_t",    "ssize_t",   "ptrdiff_t", "intptr_t",
      "uintptr_t",  "int8_t",    "int16_t",   "int32_t",   "int64_t",   "uint8_t",
      "uint16_t",   "uint32_t",  "uint64_t",  "FILE",      "__global__","__device__",
      "__host__",   "__shared__","__constant__",
  };
  return kTypes.count(s) > 0;
}

bool is_control_keyword(const std::string &s) {
  static const std::unordered_set<std::string> kCtrl = {
      "if", "for", "while", "switch", "catch", "constexpr", "co_await",
  };
  return kCtrl.count(s) > 0;
}

bool is_access_specifier(const std::string &s) {
  return s == "public" || s == "private" || s == "protected";
}

bool is_cpp_keyword(const std::string &s) {
  static const std::unordered_set<std::string> kKw = {
      "alignas",     "alignof",    "and",        "and_eq",      "asm",
      "__asm",       "__asm__",    "auto",       "bitand",      "bitor",
      "bool",        "break",      "case",       "catch",       "char",
      "char8_t",     "char16_t",   "char32_t",   "class",       "compl",
      "concept",     "const",      "consteval",  "constexpr",   "constinit",
      "const_cast",  "continue",   "co_await",   "co_return",   "co_yield",
      "decltype",    "default",    "delete",     "do",          "double",
      "dynamic_cast","else",       "enum",       "explicit",    "export",
      "extern",      "false",      "float",      "for",         "friend",
      "goto",        "if",         "import",     "inline",      "int",
      "long",        "module",     "mutable",    "namespace",   "new",
      "noexcept",    "not",        "not_eq",     "nullptr",     "operator",
      "or",          "or_eq",      "private",    "protected",   "public",
      "register",    "reinterpret_cast", "requires", "return",  "short",
      "signed",      "sizeof",     "static",     "static_assert","static_cast",
      "struct",      "switch",     "template",   "this",        "thread_local",
      "throw",       "true",       "try",        "typedef",     "typeid",
      "typename",    "union",      "unsigned",   "using",       "virtual",
      "void",        "volatile",   "wchar_t",    "while",       "xor",
      "xor_eq",      "override",   "final",      "__attribute__","__extension__",
      "__global__",  "__device__", "__host__",   "__shared__",
  };
  return kKw.count(s) > 0;
}

int check_clang_format_toggle(const std::string &comment_text) {
  // Strip leading // or /* and trailing */
  std::string body = comment_text;
  if (body.rfind("//", 0) == 0) {
    body = body.substr(2);
  } else if (body.rfind("/*", 0) == 0 && body.size() >= 4) {
    body = body.substr(2, body.size() - 4);
  }
  size_t a = 0;
  while (a < body.size() && std::isspace((unsigned char)body[a])) a++;
  size_t b = body.size();
  while (b > a && std::isspace((unsigned char)body[b - 1])) b--;
  body = body.substr(a, b - a);
  if (body.rfind("clang-format off", 0) == 0 || body.rfind("edg-format off", 0) == 0) {
    return 1;
  }
  if (body.rfind("clang-format on", 0) == 0 || body.rfind("edg-format on", 0) == 0) {
    return -1;
  }
  return 0;
}

static void build_line_offsets(const std::string &src, std::vector<size_t> &line_starts) {
  line_starts.clear();
  line_starts.push_back(0); /* 1-based line 1 starts at 0 */
  for (size_t i = 0; i < src.size(); i++) {
    if (src[i] == '\n') {
      line_starts.push_back(i + 1);
    }
  }
}

static size_t pos_to_offset(const std::vector<size_t> &line_starts, size_t src_size,
                            uint32_t line, uint32_t col) {
  if (line == 0) return 0;
  size_t idx = (size_t)(line - 1);
  if (idx >= line_starts.size()) return src_size;
  size_t off = line_starts[idx] + (col > 0 ? (size_t)(col - 1) : 0);
  return off > src_size ? src_size : off;
}

static void offset_to_line_col(const std::vector<size_t> &line_starts, size_t off,
                               uint32_t &line, uint32_t &col) {
  size_t lo = 0, hi = line_starts.size();
  while (lo + 1 < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (line_starts[mid] <= off) lo = mid;
    else hi = mid;
  }
  line = (uint32_t)(lo + 1);
  col = (uint32_t)(off - line_starts[lo] + 1);
}

// Scans src[from..to) for comments (//... and /*...*/) and whitespace/newline metadata.
static void scan_gap(const std::string &src, const std::vector<size_t> &line_starts,
                     size_t from, size_t to, std::vector<FormatToken> &out,
                     int &pending_newlines, bool &had_space, bool &had_escaped_nl) {
  size_t i = from;
  while (i < to) {
    char c = src[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
      had_space = true;
      i++;
      continue;
    }
    if (c == '\\' && i + 1 < to &&
        (src[i + 1] == '\n' || (src[i + 1] == '\r' && i + 2 < to && src[i + 2] == '\n'))) {
      had_escaped_nl = true;
      had_space = true;
      i += (src[i + 1] == '\r') ? 3 : 2;
      continue;
    }
    if (c == '\n') {
      pending_newlines++;
      had_space = false;
      i++;
      continue;
    }
    if (c == '/' && i + 1 < to && src[i + 1] == '/') {
      size_t start = i;
      i += 2;
      while (i < to && src[i] != '\n') {
        if (src[i] == '\\' && i + 1 < to && src[i + 1] == '\n') {
          i += 2;
          continue;
        }
        i++;
      }
      /* Trim trailing \r if CRLF */
      size_t end = i;
      if (end > start && src[end - 1] == '\r') end--;

      FormatToken ct;
      ct.kind = EDG_TOK_UNKNOWN;
      ct.role = TokenRole::LineComment;
      ct.is_comment = true;
      ct.offset = start;
      ct.length = end - start;
      ct.text = src.substr(start, end - start);
      offset_to_line_col(line_starts, start, ct.line, ct.col);
      uint32_t ec = 0;
      offset_to_line_col(line_starts, end > start ? end - 1 : start, ct.end_line, ec);
      ct.newlines_before = pending_newlines;
      ct.had_space_before = had_space;
      ct.is_escaped_newline_before = had_escaped_nl;
      ct.is_first_on_line = (pending_newlines > 0 || out.empty());
      ct.is_trailing_comment = (!ct.is_first_on_line && !out.empty() && !out.back().is_comment);
      out.push_back(std::move(ct));
      pending_newlines = 0;
      had_space = false;
      had_escaped_nl = false;
      continue;
    }
    if (c == '/' && i + 1 < to && src[i + 1] == '*') {
      size_t start = i;
      i += 2;
      while (i + 1 < to && !(src[i] == '*' && src[i + 1] == '/')) i++;
      if (i + 1 < to) i += 2;
      else i = to;

      FormatToken ct;
      ct.kind = EDG_TOK_UNKNOWN;
      ct.role = TokenRole::BlockComment;
      ct.is_comment = true;
      ct.offset = start;
      ct.length = i - start;
      ct.text = src.substr(start, i - start);
      offset_to_line_col(line_starts, start, ct.line, ct.col);
      uint32_t ec = 0;
      offset_to_line_col(line_starts, i > start ? i - 1 : start, ct.end_line, ec);
      ct.newlines_before = pending_newlines;
      ct.had_space_before = had_space;
      ct.is_escaped_newline_before = had_escaped_nl;
      ct.is_first_on_line = (pending_newlines > 0 || out.empty());
      ct.is_trailing_comment = (!ct.is_first_on_line && !out.empty());
      out.push_back(std::move(ct));
      pending_newlines = 0;
      had_space = false;
      had_escaped_nl = false;
      continue;
    }
    /* Unexpected byte in gap — skip safely */
    i++;
  }
}

/* Finds the actual end offset in `src` of a token starting at `start` whose
   spliced text is `tok_text` (handling `\` + `\n` continuations inside tokens
   or multi-line raw string literals). */
static size_t find_token_end(const std::string &src, size_t start,
                             const std::string &tok_text, EdgRawTokKind kind) {
  if (start >= src.size()) return src.size();
  /* A raw string ends at its `)delim"`, which the source says reliably; the
     token text EDG returns for a multi-line one does not match the file. */
  /* Not keyed on the token kind: a suffixed literal has another one. */
  {
    size_t q = start;
    while (q < src.size() && (src[q] == 'u' || src[q] == 'U' || src[q] == 'L' || src[q] == '8')) q++;
    if (q + 1 < src.size() && src[q] == 'R' && src[q + 1] == '"') {
      const size_t paren = src.find('(', q + 2);
      if (paren != std::string::npos) {
        const std::string close = ")" + src.substr(q + 2, paren - q - 2) + "\"";
        size_t end = src.find(close, paren + 1);
        if (end != std::string::npos) {
          end += close.size();
          while (end < src.size() && (isalnum((unsigned char)src[end]) || src[end] == '_')) end++;
          return end;
        }
      }
    }
  }
  /* Fast path: exact match at `start`. */
  if (start + tok_text.size() <= src.size() &&
      src.compare(start, tok_text.size(), tok_text) == 0) {
    return start + tok_text.size();
  }
  /* Raw string literals or spliced tokens: walk `src` matching `tok_text` while
     skipping backslash-newlines. */
  size_t si = start;
  size_t ti = 0;
  while (si < src.size() && ti < tok_text.size()) {
    if (src[si] == '\\' && si + 1 < src.size() &&
        (src[si + 1] == '\n' || (src[si + 1] == '\r' && si + 2 < src.size() && src[si + 2] == '\n'))) {
      si += (src[si + 1] == '\r') ? 3 : 2;
      continue;
    }
    if (src[si] == tok_text[ti]) {
      si++;
      ti++;
    } else {
      break;
    }
  }
  if (ti == tok_text.size()) return si;
  /* Fallback: advance by tok_text.size() clamped to src.size() */
  (void)kind;
  return std::min(src.size(), start + tok_text.size());
}

std::vector<FormatToken> reconstruct_tokens(const std::string &src,
                                            const EdgRawToken *raw,
                                            size_t count) {
  std::vector<size_t> line_starts;
  build_line_offsets(src, line_starts);

  std::vector<FormatToken> out;
  out.reserve(count + 64);

  size_t cursor = 0;
  int pending_newlines = 0;
  bool had_space = false;
  bool had_escaped_nl = false;

  for (size_t i = 0; i < count; i++) {
    const EdgRawToken &rt = raw[i];
    if (rt.kind == EDG_TOK_EOF || rt.kind == EDG_TOK_NEWLINE) {
      continue;
    }

    size_t tok_off = pos_to_offset(line_starts, src.size(), rt.line, rt.col);
    if (tok_off < cursor) {
      /* Guard against any position hiccup (e.g. digraphs/spliced tokens) */
      tok_off = cursor;
    }

    /* Scan gap [cursor, tok_off) for comments and whitespace/newlines */
    if (tok_off > cursor) {
      scan_gap(src, line_starts, cursor, tok_off, out, pending_newlines,
               had_space, had_escaped_nl);
    }

    std::string txt(rt.text ? rt.text : "", rt.len);
    size_t tok_end = find_token_end(src, tok_off, txt, (EdgRawTokKind)rt.kind);
    /* Use the exact original source slice if it matches cleanly, so raw strings
       and multi-line literals stay 100% verbatim. */
    std::string orig_text = (tok_end > tok_off) ? src.substr(tok_off, tok_end - tok_off) : txt;

    FormatToken ft;
    ft.kind = (EdgRawTokKind)rt.kind;
    ft.text = std::move(orig_text);
    ft.offset = tok_off;
    ft.length = tok_end - tok_off;
    ft.line = rt.line;
    ft.col = rt.col;
    uint32_t ec = 0;
    offset_to_line_col(line_starts, tok_end > tok_off ? tok_end - 1 : tok_off,
                       ft.end_line, ec);
    ft.newlines_before = pending_newlines;
    ft.had_space_before = had_space;
    ft.is_escaped_newline_before = had_escaped_nl;
    ft.is_first_on_line = (pending_newlines > 0 || out.empty());

    if (ft.kind == EDG_TOK_IDENTIFIER) {
      ft.is_keyword = is_cpp_keyword(ft.text);
      ft.is_type_keyword = is_type_keyword(ft.text);
      ft.is_control_keyword = is_control_keyword(ft.text);
      ft.is_access_specifier = is_access_specifier(ft.text);
    }

    out.push_back(std::move(ft));
    cursor = tok_end;
    pending_newlines = 0;
    had_space = false;
    had_escaped_nl = false;
  }

  /* Scan trailing gap [cursor, src.size()) for any trailing comments at EOF */
  if (cursor < src.size()) {
    scan_gap(src, line_starts, cursor, src.size(), out, pending_newlines,
             had_space, had_escaped_nl);
  }

  return out;
}

} // namespace edgfmt
