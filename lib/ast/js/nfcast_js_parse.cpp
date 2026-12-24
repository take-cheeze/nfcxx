// nfcast-js: the lexer and the recursive-descent parser (docs/notes/nfcast-js.md). No exceptions: the first syntax error is
// recorded in the Ast and the token stream jumps to its end, so every loop in the parser stops.
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>

#include "nfcast_js_ast.hpp"
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

namespace {

enum TK { TK_EOF, TK_NUM, TK_STR, TK_TEMPLATE, TK_ID, TK_PUNCT, TK_REGEX };

static const std::u16string kNoString;

struct Token {
  TK t = TK_EOF;
  int line = 0;
  int pos = -1, end = -1;  // bytes in the source
  bool nl = false;  // a line terminator came before this token
  bool escaped = false;  // TK_ID written with a \u escape (never a keyword), TK_STR with any escape
  bool big = false;      // TK_NUM: a BigInt literal, its digits (with any 0x / 0o / 0b prefix) in text
  bool legacy = false;   // a legacy octal number (017, 08) or a string with an octal escape: not in strict code
  std::uint8_t punct = 0;  // TK_PUNCT: its place in kPuncts, plus one
  int match = 0;  // an opening bracket: how many tokens on its closing one is (0: there is none)
  // What the token refers to is the source's or the lexer's (Lexer::Pool), so that tokens copy cheaply.
  std::string_view text;  // TK_ID: the name (UTF-8); TK_PUNCT: the punctuator; TK_REGEX: the flags
  char head() const { return text.empty() ? '\0' : text[0]; }  // the parser looks on at the end's token after an error
  const std::u16string* str = &kNoString;  // TK_STR: the value; TK_REGEX: the pattern
  double num = 0;
  struct Template {
    std::vector<std::u16string> strs;                // the text parts
    std::vector<std::u16string> raws;                // the same as written (for a tag)
    std::vector<std::vector<Token>> exprs;  // the substitutions
    std::vector<bool> bad;  // by string: it has an escape only a tagged template may have  // each substitution's source and line
  };
  Template* tpl = nullptr;  // TK_TEMPLATE
};

// Longer ones first among those that start alike.
static constexpr std::string_view kPuncts[] = {">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=", "=>", "==", "!=",
                                               "<=",   ">=",  "&&",  "||",  "??",  "?.",  "++",  "--",  "+=",  "-=",  "*=",   "/=", "%=", "&=",
                                               "|=",   "^=",  "<<",  ">>",  "**",  "{",   "}",   "(",   ")",   "[",   "]",    ";",  ",",  "<",
                                               ">",    "+",   "-",   "*",   "/",   "%",   "&",   "|",   "^",   "!",   "~",    "?",  ":",  "=",
                                               "."};
static constexpr int kPunctCount = sizeof kPuncts / sizeof *kPuncts;
static constexpr int punct_id(std::string_view s) {
  for (int k = 0; k < kPunctCount; k++)
    if (kPuncts[k] == s) return k + 1;
  return 0;
}
// By first character: the places in kPuncts to look at, ended by -1.
struct PunctIndex {
  std::int8_t at[128][8] = {};
  constexpr PunctIndex() {
    for (int c = 0; c < 128; c++) {
      int n = 0;
      for (int k = 0; k < kPunctCount; k++)
        if (kPuncts[k][0] == c) at[c][n++] = static_cast<std::int8_t>(k);
      at[c][n] = -1;
    }
  }
};
static constexpr PunctIndex kPunctIndex;

static void push_cp(std::u16string& s, std::uint32_t cp) {
  if (cp >= 0x10000) {
    cp -= 0x10000;
    s.push_back(static_cast<char16_t>(0xd800 + (cp >> 10)));
    s.push_back(static_cast<char16_t>(0xdc00 + (cp & 0x3ff)));
  } else {
    s.push_back(static_cast<char16_t>(cp));
  }
}

// The parser asks these of every token many times over: WORD's length is known, so a mismatch is mostly one comparison.
template <std::size_t N>
inline bool same(std::string_view text, const char (&word)[N]) {
  return text.size() == N - 1 && memcmp(text.data(), word, N - 1) == 0;
}

struct Lexer {
  bool module = false;  // module code has no HTML-like comments
  std::string_view src;
  std::size_t i = 0;
  int line = 1;
  std::vector<Token> toks;
  struct Pool {
    std::deque<std::string> names;  // identifiers written with escapes, digits of BigInts
    std::deque<std::u16string> strs;
    std::deque<Token::Template> tpls;
  } pool;
  std::string_view keep(std::string s) { return pool.names.emplace_back(std::move(s)); }
  std::string err;
  int err_line = 0;
  bool legacy_escape = false;  // the last escape() read a legacy octal escape

  void fail(const std::string& m) {
    if (err.empty()) {
      err = m;
      err_line = line;
    }
    i = src.size();
  }
  char at(std::size_t k) const { return k < src.size() ? src[k] : '\0'; }
  static bool id_start(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80; }
  static bool id_part(unsigned char c) { return id_start(c) || (c >= '0' && c <= '9'); }
  // The code point of the UTF-8 sequence at K (LEN: its bytes); 0 for a broken one.
  std::uint32_t cp_at(std::size_t k, int& len) const {
    unsigned char c = src[k];
    len = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
    if (len == 1 || k + len > src.size()) return c < 0x80 ? c : 0;
    std::uint32_t cp = c & (len == 2 ? 0x1f : len == 3 ? 0x0f : 0x07);
    for (int q = 1; q < len; q++) cp = (cp << 6) | (static_cast<unsigned char>(src[k + q]) & 0x3f);
    return cp;
  }
  static bool is_space_cp(std::uint32_t c) { return c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff; }
  static bool is_line_cp(std::uint32_t c) { return c == 0x2028 || c == 0x2029; }
  // A non-ASCII byte at K starts a character of an identifier (not white space, a line terminator or U+180E).
  // Whether the character at K may be in an identifier (START: begin one).
  bool id_cp(std::size_t k, bool start = false) const {
    if (static_cast<unsigned char>(src[k]) < 0x80) return true;
    if ((static_cast<unsigned char>(src[k]) & 0xc0) == 0x80) return !start || k == 0 || static_cast<unsigned char>(src[k - 1]) >= 0x80;  // inside a character already taken
    int len;
    std::uint32_t c = cp_at(k, len);
    return unicode_id(c, start);
  }
  static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

  // YIELD_AWAIT: after `yield` / `await` a slash starts a regular expression where they are the operators and divides
  // where they are names. Which it is, is guessed from the generator and async bodies open at this point.
  int gen_open = 0, async_open = 0;
  bool pending_gen = false, pending_async = false;  // function* / async seen: the body's { is still to come
  // SLASH: what a slash is after `)` or `}` depends on what the bracket closed: after the head of an if, a loop or a
  // `with`, and after a block or a declaration's body, a regular expression; after an expression, a division.
  struct Open {
    char c;
    bool operand;    // what it closes is an operand
    bool object;     // {: an object literal
    std::uint8_t k;  // {: 1 a generator's body, 2 an async function's
    int questions;   // the state around it, for when it is closed
    std::size_t at;  // its token
    bool pending_body, body_operand;
  };
  void push_open(char c, bool operand, bool object, std::uint8_t k) {
    open.push_back({c, operand, object, k, questions, toks.size(), pending_body && c != '{', body_operand});
    questions = 0;
    pending_body = false;
  }
  std::vector<Open> open;
  bool operand_before = false;     // the last token ends an operand
  bool after_head = false;         // the last token is the ) of an if, a loop or a `with`
  bool colon_expr = false;         // the last token is a : that a value follows
  bool pending_body = false, body_operand = false;  // `function` or `class` seen: whether the { to come closes an operand
  int questions = 0;               // ? still without their :

  // The next token begins a statement (P: the last one).
  bool statement_start(const Token* p) const {
    if (!p) return open.empty();
    if (p->t == TK_PUNCT) {
      if (same(p->text, ";")) return true;
      if (same(p->text, "{")) return !open.empty() && !open.back().object;
      if (same(p->text, "}")) return !operand_before;
      if (same(p->text, ")")) return after_head;
      return same(p->text, ":") && !colon_expr;
    }
    return p->t == TK_ID && !p->escaped && (same(p->text, "else") || same(p->text, "do") || same(p->text, "default") || same(p->text, "export"));
  }
  static bool operator_word(std::string_view s) {
    if (s.empty()) return false;
    switch (s[0]) {
      case 'b': return same(s, "break");
      case 'c': return same(s, "case") || same(s, "continue");
      case 'd': return same(s, "delete") || same(s, "do");
      case 'e': return same(s, "else") || same(s, "extends");
      case 'i': return same(s, "instanceof") || same(s, "in");
      case 'n': return same(s, "new");
      case 'o': return same(s, "of");
      case 'r': return same(s, "return");
      case 't': return same(s, "typeof") || same(s, "throw");
      case 'v': return same(s, "void");
      default: return false;
    }
  }
  void track(const Token& t) {
    const Token* p = toks.empty() ? nullptr : &toks.back();
    bool member = p && p->t == TK_PUNCT && (same(p->text, ".") || same(p->text, "?."));
    bool head = after_head, colon = colon_expr;
    after_head = colon_expr = false;
    if (t.t != TK_PUNCT) {
      if (t.t == TK_ID && !t.escaped && !member) {
        if (same(t.text, "async")) pending_async = true;
        if (same(t.text, "function") || same(t.text, "class")) {
          const Token* q = p;
          if (q && q->t == TK_ID && same(q->text, "async")) q = toks.size() > 1 ? &toks[toks.size() - 2] : nullptr;
          after_head = head, colon_expr = colon;
          pending_body = true;
          body_operand = !statement_start(q) && !(t.nl && operand_before);
          after_head = colon_expr = false;
        }
        operand_before = !operator_word(t.text);
        // `of` is an operator only after what a for loop assigns to: in a/of/b it is a name
        if (!operand_before && same(t.text, "of") && !(p && (p->t == TK_ID || same(p->text, "]") || same(p->text, "}") || same(p->text, ")")))) operand_before = true;
        if (same(t.text, "yield")) operand_before = !(gen_open > 0 || pending_gen);  // YIELD_AWAIT
        if (same(t.text, "await")) operand_before = !(module || async_open > 0 || pending_async);
      } else {
        operand_before = true;
      }
      return;
    }
    if (same(t.text, "*")) {
      if (p && ((p->t == TK_ID && (same(p->text, "function") || same(p->text, "static") || same(p->text, "async"))) ||
                (p->t == TK_PUNCT && (same(p->text, "{") || same(p->text, ",") || same(p->text, ";") || same(p->text, "}")))))
        pending_gen = true;
    } else if (same(t.text, "(") || same(t.text, "[")) {
      const Token* q = p;  // for await (
      if (q && q->t == TK_ID && same(q->text, "await") && toks.size() > 1) q = &toks[toks.size() - 2];
      bool dotted = q && q != &toks[0] && (q - 1)->t == TK_PUNCT && same((q - 1)->text, ".");
      bool of_head = t.head() == '(' && q && q->t == TK_ID && !dotted && (same(q->text, "if") || same(q->text, "while") || same(q->text, "for") || same(q->text, "with"));
      push_open(t.head(), !of_head, false, 0);
    } else if (same(t.text, "{")) {
      std::uint8_t k = 0;
      bool params = p && p->t == TK_PUNCT && (same(p->text, "=>") || (same(p->text, ")") && !head));
      if (params) {
        k = static_cast<std::uint8_t>((pending_gen ? 1 : 0) | (pending_async ? 2 : 0));
        pending_gen = pending_async = false;
      }
      gen_open += k & 1;
      async_open += k >> 1;
      after_head = head, colon_expr = colon;
      bool stmt = statement_start(p) || (p && p->t == TK_ID && !operator_word(p->text));  // also after try, finally, catch, static
      after_head = colon_expr = false;
      if (pending_body) push_open('{', body_operand, false, k);
      else if (params) push_open('{', false, false, k);
      else push_open('{', !stmt, !stmt, k);
    } else if (same(t.text, "}") || same(t.text, ")") || same(t.text, "]")) {
      operand_before = true;
      if (!open.empty()) {
        toks[open.back().at].match = static_cast<int>(toks.size() - open.back().at);
        operand_before = open.back().operand;
        after_head = t.head() == ')' && !operand_before;
        gen_open -= open.back().k & 1;
        async_open -= open.back().k >> 1;
        questions = open.back().questions;
        pending_body = open.back().pending_body;
        body_operand = open.back().body_operand;
        open.pop_back();
      }
      return;
    } else if (same(t.text, ";")) {
      pending_gen = pending_async = pending_body = false;
      questions = 0;
    } else if (same(t.text, "?")) {
      questions++;
    } else if (same(t.text, ":")) {
      colon_expr = questions > 0 || (!open.empty() && (open.back().object || open.back().c != '{'));
      if (questions > 0) questions--;
      pending_body = false;  // { class: ... }
    } else if (same(t.text, "++") || same(t.text, "--")) {
      operand_before = operand_before && !t.nl;  // postfix, or prefix
      return;
    }
    operand_before = false;
  }

  // One escape sequence after the backslash at I; appends to OUT.
  void escape(std::u16string& out) {
    char c = at(i++);
    switch (c) {
      case 'n': out.push_back('\n'); break;
      case 't': out.push_back('\t'); break;
      case 'r': out.push_back('\r'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'v': out.push_back('\v'); break;
      case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
        if (c == '0' && !(at(i) >= '0' && at(i) <= '9')) {
          out.push_back(0);
          break;
        }
        legacy_escape = true;  // Annex B: up to three octal digits, at most 255
        int v = c - '0';
        for (int k = 0; k < 2 && at(i) >= '0' && at(i) <= '7' && v * 8 + (at(i) - '0') <= 255; k++) v = v * 8 + (src[i++] - '0');
        out.push_back(static_cast<char16_t>(v));
        break;
      }
      case '8': case '9':
        legacy_escape = true;
        out.push_back(c);
        break;
      case '\r':
        if (at(i) == '\n') i++;
        line++;
        break;
      case '\n': line++; break;
      case 'x': {
        int a = hexv(at(i)), b = hexv(at(i + 1));
        if (a < 0 || b < 0) return fail("Invalid hexadecimal escape sequence");
        out.push_back(static_cast<char16_t>(a * 16 + b));
        i += 2;
        break;
      }
      case 'u': {
        std::uint32_t cp = 0;
        if (at(i) == '{') {
          i++;
          bool digits = false;
          while (at(i) != '}') {
            int h = hexv(at(i++));
            if (h < 0 || cp > 0x10ffff) return fail("Invalid Unicode escape sequence");
            cp = cp * 16 + h;
            digits = true;
          }
          if (!digits || cp > 0x10ffff) return fail("Invalid Unicode escape sequence");
          i++;
          push_cp(out, cp);
        } else {
          for (int k = 0; k < 4; k++) {
            int h = hexv(at(i++));
            if (h < 0) return fail("Invalid Unicode escape sequence");
            cp = cp * 16 + h;
          }
          out.push_back(static_cast<char16_t>(cp));
        }
        break;
      }
      default: {
        // Any other character stands for itself (a UTF-8 sequence is copied whole), but a line terminator is a continuation.
        std::size_t b = i - 1, e = i;
        i = b;
        if (line_end()) {
          i = b + 3;
          line++;
          break;
        }
        while (e < src.size() && (static_cast<unsigned char>(src[e]) & 0xc0) == 0x80) e++;
        out += utf8_to_utf16(src.substr(b, e - b));
        i = e;
      }
    }
  }

  // At U+2028 or U+2029.
  bool wide_line_end() const { return i + 2 < src.size() && src[i] == '\xe2' && src[i + 1] == '\x80' && (src[i + 2] == '\xa8' || src[i + 2] == '\xa9'); }
  bool line_end() const { return i < src.size() && (src[i] == '\n' || src[i] == '\r' || wide_line_end()); }

  // The tokens of a `${ ... }` substitution, which starts at I (just past the `{`), up to the matching `}`.
  std::vector<Token> substitution() {
    std::vector<Token> outer;
    std::vector<Open> brackets;
    int saved = 0;
    outer.swap(toks);
    brackets.swap(open);
    operand_before = after_head = colon_expr = pending_body = false;
    std::swap(questions, saved);
    if (++nesting > 100) fail("Too much nesting");
    else run(true);
    nesting--;
    outer.swap(toks);
    brackets.swap(open);
    questions = saved;
    return outer;
  }
  int nesting = 0;

  void number(Token& t) {
    std::size_t b = i;
    if (src[i] == '0' && (at(i + 1) == 'x' || at(i + 1) == 'X' || at(i + 1) == 'o' || at(i + 1) == 'O' || at(i + 1) == 'b' || at(i + 1) == 'B')) {
      int radix = at(i + 1) == 'x' || at(i + 1) == 'X' ? 16 : at(i + 1) == 'o' || at(i + 1) == 'O' ? 8 : 2;
      i += 2;
      double v = 0;
      std::size_t digits = 0;
      for (;; i++) {
        if (at(i) == '_') continue;
        int h = hexv(at(i));
        if (h < 0 || h >= radix) break;
        v = v * radix + h;
        digits++;
      }
      if (!digits) return fail("Invalid number");
      t.num = v;
    } else {
      std::string s;
      auto digits = [&] {
        while ((at(i) >= '0' && at(i) <= '9') || at(i) == '_') {
          if (src[i] != '_') s.push_back(src[i]);
          i++;
        }
      };
      digits();
      if (at(i) == '.') {
        s.push_back('.');
        i++;
        digits();
      }
      if (at(i) == 'e' || at(i) == 'E') {
        std::size_t save = i;
        std::string exp = "e";
        i++;
        if (at(i) == '+' || at(i) == '-') exp.push_back(src[i++]);
        if (at(i) >= '0' && at(i) <= '9') {
          s += exp;
          digits();
        } else {
          i = save;
        }
      }
      bool octal = s.size() > 1 && s[0] == '0' && s.find_first_not_of("01234567") == std::string::npos;  // legacy 017
      t.num = octal ? static_cast<double>(strtoull(s.c_str(), nullptr, 8)) : strtod(s.c_str(), nullptr);
      t.legacy = s.size() > 1 && s[0] == '0' && s[1] >= '0' && s[1] <= '9';
    }
    if (at(i) == 'n') {
      std::string digits;
      for (std::size_t q = b; q < i; q++)
        if (src[q] != '_') digits.push_back(src[q]);
      bool prefix = digits.size() > 1 && digits[0] == '0' && !(digits[1] >= '0' && digits[1] <= '9');
      if (digits.find_first_of(prefix ? "." : ".eE") != std::string::npos || (!prefix && digits.size() > 1 && digits[0] == '0')) return fail("Invalid BigInt literal");
      t.big = true;
      t.text = keep(digits);
      i++;
    }
    if (id_start(static_cast<unsigned char>(at(i))) && id_cp(i, true)) return fail("Identifier directly after number");
    // A numeric separator stands between two digits, and not in a number with a leading zero.
    std::string_view raw = src.substr(b, i - b);
    bool hex = raw.size() > 1 && (raw[1] == 'x' || raw[1] == 'X');
    bool prefixed = raw.size() > 1 && raw[0] == '0' && !(raw[1] >= '0' && raw[1] <= '9') && raw[1] != '.' && raw[1] != '_' && raw[1] != 'e' && raw[1] != 'E';
    for (std::size_t k = 0; k < raw.size(); k++) {
      if (raw[k] != '_') continue;
      auto digit = [&](char ch) { return (ch >= '0' && ch <= '9') || (hex && hexv(ch) >= 0); };
      bool ok = k > 0 && k + 1 < raw.size() && digit(raw[k - 1]) && digit(raw[k + 1]) && !(prefixed && k == 2) && !(raw[0] == '0' && !prefixed && raw.size() > 1 && raw[1] != '.');
      if (!ok) return fail("Numeric separators are not allowed here");
    }
  }

  // SUB: a template's substitution; ends at the } that closes it.
  void run(bool sub = false) {
    toks.reserve(src.size() / 4 + 8);
    bool nl = false;
    while (i < src.size()) {
      unsigned char c = src[i];
      if (c == '\n') {
        line++, nl = true, i++;
        continue;
      }
      if (c == ' ' || c == '\t' || c == '\v' || c == '\f') {
        i++;
        continue;
      }
      if (c == '\r') {
        if (at(i + 1) != '\n') line++;
        nl = true, i++;
        continue;
      }
      if (c >= 0x80) {  // Unicode white space and line terminators
        int len;
        std::uint32_t cp = cp_at(i, len);
        if (is_space_cp(cp) || is_line_cp(cp)) {
          if (is_line_cp(cp)) line++, nl = true;
          i += len;
          continue;
        }
        if (cp == 0x180e || cp == 0) return fail("Invalid or unexpected token");
      }
      if (sub && c == '}' && open.empty()) {
        Token eof;
        eof.line = line;
        eof.nl = true;
        eof.pos = eof.end = static_cast<int>(i);
        toks.push_back(eof);
        i++;
        return;
      }
      if ((c == '/' && at(i + 1) == '/') || (!module && ((c == '<' && src.compare(i, 4, "<!--") == 0) || (c == '-' && src.compare(i, 3, "-->") == 0 && (nl || toks.empty()))))) {
        // Annex B: <!-- and a line-leading --> start comments too. The comment ends at any line terminator.
        while (i < src.size() && !line_end()) i++;
        continue;
      }
      if (c == '/' && at(i + 1) == '*') {
        i += 2;
        while (i < src.size() && !(src[i] == '*' && at(i + 1) == '/')) {
          if (line_end()) nl = true;
          if (src[i] == '\n') line++;
          i++;
        }
        if (i >= src.size()) return fail("Unterminated comment");
        i += 2;
        continue;
      }
      if (c == '#' && i == 0 && at(1) == '!') {  // a hashbang line
        while (i < src.size() && !line_end()) i++;
        continue;
      }
      Token t;
      t.line = line;
      t.pos = static_cast<int>(i);
      t.nl = nl;
      nl = false;
      if ((c >= '0' && c <= '9') || (c == '.' && at(i + 1) >= '0' && at(i + 1) <= '9')) {
        t.t = TK_NUM;
        number(t);
      } else if (id_start(c) || c == '\\' || (c == '#' && (id_start(static_cast<unsigned char>(at(i + 1))) || at(i + 1) == '\\'))) {
        t.t = TK_ID;
        std::size_t start = i;
        if (c == '#') i++;
        while (i < src.size() && static_cast<unsigned char>(src[i]) < 0x80 && id_part(static_cast<unsigned char>(src[i]))) i++;
        if (i < src.size() && (src[i] == '\\' || static_cast<unsigned char>(src[i]) >= 0x80)) {  // the general case, from the start again
        i = start;
        std::string name;
        if (c == '#') name.push_back(src[i++]);
        while (i < src.size() && ((id_part(static_cast<unsigned char>(src[i])) && id_cp(i, name.empty() || same(name, "#"))) || src[i] == '\\')) {
          if (src[i] == '\\') {
            if (at(i + 1) != 'u') return fail("Invalid Unicode escape sequence");
            i++;
            std::u16string one;
            escape(one);
            if (!err.empty()) return;
            {
              std::uint32_t ch = one.empty() ? 0 : one[0];
              if (one.size() == 2) ch = 0x10000 + ((ch - 0xd800) << 10) + (one[1] - 0xdc00);
              bool first = name.empty() || same(name, "#");
              bool ok = ch < 0x80 ? (first ? id_start(static_cast<unsigned char>(ch)) : id_part(static_cast<unsigned char>(ch))) : unicode_id(ch, first);
              if (!ok) return fail("Invalid Unicode escape sequence in an identifier");
            }
            name += utf16_to_utf8(one);
            t.escaped = true;
            continue;
          }
          std::size_t b = i++;
          while (i < src.size() && static_cast<unsigned char>(src[i]) < 0x80 && id_part(static_cast<unsigned char>(src[i]))) i++;
          name.append(src, b, i - b);
        }
        if (name.empty() || same(name, "#")) return fail("Invalid or unexpected token");
        t.text = keep(std::move(name));
        } else {
          t.text = src.substr(start, i - start);
          if (same(t.text, "#")) return fail("Invalid or unexpected token");
        }
      } else if (c == '"' || c == '\'') {
        t.t = TK_STR;
        std::u16string& str = pool.strs.emplace_back();
        t.str = &str;
        i++;
        std::size_t b = i;
        for (;;) {
          if (i >= src.size() || src[i] == '\n' || src[i] == '\r') return fail("Unterminated string");
          if (src[i] == static_cast<char>(c)) break;
          if (src[i] == '\\') {
            str += utf8_to_utf16(src.substr(b, i - b));
            i++;
            legacy_escape = false;
            escape(str);
            t.legacy |= legacy_escape;
            t.escaped = true;
            b = i;
          } else {
            i++;
          }
        }
        str += utf8_to_utf16(src.substr(b, i - b));
        i++;
      } else if (c == '`') {
        t.t = TK_TEMPLATE;
        t.tpl = &pool.tpls.emplace_back();
        i++;
        std::u16string cur;
        bool bad = false;
        std::size_t b = i, raw0 = i;
        auto text = [&](std::size_t from, std::size_t end) {
          std::u16string r = utf8_to_utf16(src.substr(from, end - from));
          for (std::size_t k = 0; k < r.size(); k++)  // CR LF and CR read as LF
            if (r[k] == '\r') {
              if (k + 1 < r.size() && r[k + 1] == '\n') r.erase(k, 1);
              else r[k] = '\n';
            }
          return r;
        };
        auto raw = [&](std::size_t end) { t.tpl->raws.push_back(text(raw0, end)); };
        for (;;) {
          if (i >= src.size()) return fail("Unterminated template literal");
          char d = src[i];
          if (d == '`') break;
          if (d == '\\') {
            cur += text(b, i);
            i++;
            legacy_escape = false;
            std::size_t from = i;
            escape(cur);
            if (legacy_escape || !err.empty()) {  // allowed in a tagged template: the raw text is what counts
              bad = true;
              err.clear();
              i = from + 1;
            }
            b = i;
          } else if (d == '$' && at(i + 1) == '{') {
            cur += text(b, i);
            t.tpl->strs.push_back(cur);
            raw(i);
            cur.clear();
            t.tpl->bad.push_back(bad);
            bad = false;
            i += 2;
            t.tpl->exprs.push_back(substitution());
            if (!err.empty()) return;
            b = raw0 = i;
          } else {
            if (d == '\n') line++;
            i++;
          }
        }
        cur += text(b, i);
        t.tpl->strs.push_back(cur);
        t.tpl->bad.push_back(bad);
        raw(i);
        i++;
      } else if (c == '/' && !operand_before) {
        t.t = TK_REGEX;
        i++;
        std::size_t b = i;
        bool in_class = false;
        for (;;) {
          if (i >= src.size() || line_end())
            return fail("Unterminated regular expression");
          if (src[i] == '\\') {
            i++;  // the escaped character: not a line terminator either
            if (i < src.size() && !line_end()) i++;
            continue;
          }
          if (src[i] == '[') in_class = true;
          else if (src[i] == ']') in_class = false;
          else if (src[i] == '/' && !in_class) break;
          i++;
        }
        t.str = &pool.strs.emplace_back(utf8_to_utf16(src.substr(b, i - b)));
        i++;
        b = i;
        while (i < src.size() && id_part(static_cast<unsigned char>(src[i])) && id_cp(i)) i++;
        t.text = src.substr(b, i - b);
      } else {
        t.t = TK_PUNCT;
        static constexpr std::int8_t none[1] = {-1};
        for (const std::int8_t* k = c < 128 ? kPunctIndex.at[c] : none; *k >= 0; k++) {
          std::string_view p = kPuncts[*k];
          std::size_t n = p.size();
          if (src.compare(i, n, p) == 0) {
            if (n == 2 && p[0] == '?' && p[1] == '.' && at(i + 2) >= '0' && at(i + 2) <= '9') continue;  // a ? .5 : b
            t.text = p;
            t.punct = static_cast<std::uint8_t>(*k + 1);
            break;
          }
        }
        if (t.text.empty()) return fail(std::string("Invalid or unexpected token '") + static_cast<char>(c) + "'");
        i += t.text.size();
      }
      if (!err.empty()) return;
      t.end = static_cast<int>(i);
      track(t);
      toks.push_back(t);
    }
    if (sub) return fail("Unterminated template literal");
    Token eof;
    eof.line = line;
    eof.nl = true;
    toks.push_back(eof);
  }
};

struct Parser {
  Ast& ast;
  std::vector<Token> toks;
  std::size_t p = 0;
  int depth = 0;
  bool no_in = false;  // inside a for statement's head: `in` is not an operator
  int ctx = 0;         // FF_GENERATOR: `yield` is an operator here; FF_ASYNC: `await` is
  bool strict = false;
  bool module = false;        // parsing a module
  int arrow_depth = 0;        // with fn_depth 0: whether an await is the module's own
  int fn_depth = 0;           // inside a function that is not an arrow: new.target is allowed
  bool in_params = false;     // a generator's or async function's parameters: no yield / await expressions
  bool static_block = false;  // directly in a class static block: `await` is no name
  bool no_arguments = false;  // a class field initializer or static block: `arguments` is not allowed
  bool tagged_template = false;  // the template about to be read has a tag
  Node* last_paren = nullptr;    // the last expression that was in parentheses
  bool saw_eval = false;         // the function being parsed calls eval(...)
  bool super_prop = false, super_call = false;  // where super.x and super() are allowed

  Parser(Ast& a, std::vector<Token> t) : ast(a), toks(std::move(t)) {}

  Token& tok() { return toks[p]; }
  Token& peek(std::size_t n = 1) { return toks[p + n < toks.size() ? p + n : toks.size() - 1]; }
  bool eof() { return tok().t == TK_EOF; }
  void next() {
    if (p + 1 < toks.size()) p++;
  }
  template <std::size_t N>
  bool is(const char (&punct)[N]) { return tok().t == TK_PUNCT && same(tok().text, punct); }
  template <std::size_t N>
  bool is_kw(const char (&kw)[N]) { return tok().t == TK_ID && !tok().escaped && same(tok().text, kw); }
  template <std::size_t N>
  bool peek_is(const char (&punct)[N], std::size_t n = 1) { return peek(n).t == TK_PUNCT && same(peek(n).text, punct); }
  template <std::size_t N>
  bool eat(const char (&punct)[N]) {
    if (!is(punct)) return false;
    next();
    return true;
  }
  template <std::size_t N>
  bool eat_kw(const char (&kw)[N]) {
    if (!is_kw(kw)) return false;
    next();
    return true;
  }
  void fail(const std::string& m) {
    if (ast.error.empty()) {
      ast.error = m;
      ast.error_line = tok().line;
    }
    p = toks.size() - 1;
  }
  bool failed() { return !ast.error.empty(); }
  std::string describe() {
    Token& t = tok();
    switch (t.t) {
      case TK_EOF: return "end of input";
      case TK_NUM: return "number";
      case TK_STR: return "string";
      case TK_TEMPLATE: return "template string";
      case TK_REGEX: return "regular expression";
      default: return "token '" + std::string(t.text) + "'";
    }
  }
  void unexpected() { fail("Unexpected " + describe()); }
  template <std::size_t N>
  void expect(const char (&punct)[N]) {
    if (!eat(punct)) fail("Unexpected " + describe() + ", expected '" + punct + "'");
  }
  // A list goes on: not at its closing punctuator, the end of input or an error.
  template <std::size_t N>
  bool more(const char (&close)[N]) { return !failed() && !eof() && !is(close); }
  Node* mk(NodeType t, int line = -1) {
    Node* n = ast.make();
    n->t = t;
    n->line = line < 0 ? tok().line : line;
    return n;
  }
  Node* ident(std::string_view name, int line) {
    Node* n = mk(N_IDENT, line);
    n->s = utf8_to_utf16(name);
    return n;
  }
  // What the parser recurses on: a count of nested constructs, and the bytes of C stack they took (ParseContext::c_stack).
  std::uintptr_t c_origin = 0;
  std::size_t c_stack = 0;
  struct Depth {
    Parser& P;
    explicit Depth(Parser& p) : P(p) {
      if (++P.depth > 1200) P.fail("Too much nesting");
      else if (P.c_stack) {
        std::uintptr_t at = StateImpl::c_here();
        if ((at > P.c_origin ? at - P.c_origin : P.c_origin - at) > P.c_stack) P.fail("Too much nesting");
      }
    }
    ~Depth() { P.depth--; }
  };

  static bool strict_reserved(std::string_view s) {
    if (s.empty()) return false;
    switch (s[0]) {
      case 'i': return same(s, "implements") || same(s, "interface");
      case 'l': return same(s, "let");
      case 'p': return same(s, "package") || same(s, "private") || same(s, "protected") || same(s, "public");
      case 's': return same(s, "static");
      case 'y': return same(s, "yield");
      default: return false;
    }
  }

  // The names a binding target (an identifier or a pattern) binds.
  static void bound_names(Node* t, std::vector<std::u16string>& out) {
    if (!t) return;
    switch (t->t) {
      case N_IDENT: out.push_back(t->s); break;
      case N_ASSIGN:
      case N_SPREAD: bound_names(t->a, out); break;
      case N_ARRAY:
        for (Node* e : t->k) bound_names(e, out);
        break;
      case N_OBJECT:
        for (Node* pr : t->k) bound_names(pr->b, out);
        break;
      default: break;
    }
  }

  // The tokens from Q start a directive prologue with "use strict" (Q: just past a function body's `{`, or 0).
  bool use_strict_ahead(std::size_t q) {
    for (; q < toks.size() && toks[q].t == TK_STR; q++) {
      const Token& n = toks[q + 1 < toks.size() ? q + 1 : q];
      bool ends = n.t == TK_EOF || n.nl || (n.t == TK_PUNCT && (same(n.text, ";") || same(n.text, "}")));
      if (!ends) return false;
      if (*toks[q].str == u"use strict" && !toks[q].escaped) return true;
      if (n.t == TK_PUNCT && same(n.text, ";")) q++;
    }
    return false;
  }

  // Checks a name about to be bound or referenced against what the context reserves.
  void check_name(std::string_view w, bool binding) {
    if (module && same(w, "await")) fail("'await' is reserved in a module");
    if (static_block && same(w, "await")) fail("'await' is reserved in a class static block");
    if (strict && (strict_reserved(w) || (binding && (same(w, "eval") || same(w, "arguments"))))) fail("Unexpected strict mode reserved word or eval / arguments '" + std::string(w) + "'");
    else if ((ctx & FF_GENERATOR) && same(w, "yield")) fail("'yield' is reserved inside a generator");
    else if ((ctx & FF_ASYNC) && same(w, "await")) fail("'await' is reserved inside an async function");
    else if (no_arguments && same(w, "arguments") && !binding) fail("'arguments' is not allowed in a class field initializer or static block");
  }

  static bool reserved(std::string_view s) {
    if (s.empty()) return false;
    switch (s[0]) {
      case 'b': return same(s, "break");
      case 'c': return same(s, "case") || same(s, "catch") || same(s, "class") || same(s, "const") || same(s, "continue");
      case 'd': return same(s, "debugger") || same(s, "default") || same(s, "delete") || same(s, "do");
      case 'e': return same(s, "else") || same(s, "export") || same(s, "extends") || same(s, "enum");
      case 'f': return same(s, "finally") || same(s, "for") || same(s, "function") || same(s, "false");
      case 'i': return same(s, "if") || same(s, "import") || same(s, "in") || same(s, "instanceof");
      case 'n': return same(s, "new") || same(s, "null");
      case 'r': return same(s, "return");
      case 's': return same(s, "super") || same(s, "switch");
      case 't': return same(s, "this") || same(s, "throw") || same(s, "try") || same(s, "typeof") || same(s, "true");
      case 'v': return same(s, "var") || same(s, "void");
      case 'w': return same(s, "while") || same(s, "with");
      default: return false;
    }
  }

  void semicolon() {
    if (eat(";")) return;
    if (is("}") || eof() || tok().nl) return;
    unexpected();
  }

  std::string_view binding_name() {
    if (tok().t != TK_ID || reserved(tok().text) || tok().head() == '#') {
      unexpected();
      return "_";
    }
    std::string_view s = tok().text;
    check_name(s, true);
    next();
    return s;
  }

  // ---- statements ----

  // ---- using declarations: consts registered with a per-block stack (%u) that is disposed when the block is left ----

  int using_kind = 0;  // the statement list being parsed has `using` (1) or `await using` (2) declarations
  bool using_ahead(std::size_t at, bool of = false) {
    if (at + 1 >= toks.size()) return false;
    const Token &u = toks[at], &n = toks[at + 1];
    return u.t == TK_ID && same(u.text, "using") && !u.escaped && n.t == TK_ID && !n.nl && !reserved(n.text) && (of || !same(n.text, "of") || (at + 2 < toks.size() && toks[at + 2].t == TK_PUNCT && same(toks[at + 2].text, "=")));
  }
  Node* helper_call(const char* name, std::vector<Node*> args, int flags = 0) {
    Node* n = mk(N_HELPERCALL);
    n->s = utf8_to_utf16(name);
    n->k = std::move(args);
    n->flags = flags;
    return n;
  }
  // At `using`; an `await` before it was taken by the caller.
  Node* using_decl(bool await) {
    Node* v = mk(N_VAR);
    v->op = 'c';
    if (await && module && !fn_depth && !arrow_depth) ast.has_tla = true;
    next();
    do {
      Node* d = mk(N_DECL);
      if (is("[") || is("{")) fail("A using declaration may not have a binding pattern");
      d->a = binding_target();
      if (d->a->t == N_IDENT && d->a->s == u"let") fail("let is disallowed as a lexically bound name");
      if (!eat("=")) {
        fail("Missing initializer in using declaration");
        break;
      }
      d->b = helper_call(await ? "usingAddAsync" : "usingAdd", {ident("%u", d->line), assign()});
      v->k.push_back(d);
    } while (!failed() && eat(","));
    using_kind |= await ? 2 : 1;
    return v;
  }
  // { ... } with using declarations of KIND becomes { const %u = stack; try { ... } catch (%e) { note } finally { dispose } }.
  void wrap_using(Node* b, int kind) {
    if (!kind || failed()) return;
    int at = b->line;
    Node* decl = mk(N_VAR, at);
    decl->op = 'c';
    Node* d = mk(N_DECL, at);
    d->a = ident("%u", at);
    d->b = helper_call("usingStack", {});
    decl->k.push_back(d);
    Node* t = mk(N_TRY, at);
    t->flags = 1;
    t->a = mk(N_BLOCK, at);
    t->a->k = std::move(b->k);
    t->b = ident("%e", at);
    t->c = mk(N_BLOCK, at);
    Node* note = mk(N_EXPR, at);
    note->a = helper_call("usingFail", {ident("%u", at), ident("%e", at)});
    t->c->k.push_back(note);
    t->d = mk(N_BLOCK, at);
    Node* done = mk(N_EXPR, at);
    done->a = helper_call((kind & 2) ? "usingDoneAsync" : "usingDone", {ident("%u", at)}, (kind & 2) ? 1 : 0);
    t->d->k.push_back(done);
    b->k.clear();
    b->k.push_back(decl);
    b->k.push_back(t);
  }

  // ---- modules ----

  int request(const std::u16string& specifier, bool defer, const std::u16string& type) {
    for (std::size_t i = 0; i < ast.requests.size(); i++)
      if (ast.requests[i] == specifier && ast.deferred[i] == defer && ast.types[i] == type) return static_cast<int>(i);
    ast.requests.push_back(specifier);
    ast.types.push_back(type);
    ast.deferred.push_back(defer);
    return static_cast<int>(ast.requests.size()) - 1;
  }
  // After `from`: the module specifier, and import attributes, of which `type` is used.
  int from_clause(bool defer = false) {
    if (tok().t != TK_STR) {
      unexpected();
      return 0;
    }
    std::u16string specifier = *tok().str, type;
    next();
    if (is_kw("with") && peek_is("{")) {
      next();
      next();
      std::vector<std::u16string> keys;
      while (more("}")) {
        if (tok().t != TK_ID && tok().t != TK_STR) unexpected();
        std::u16string key = tok().t == TK_STR ? *tok().str : utf8_to_utf16(tok().text);
        for (auto& k : keys)
          if (k == key) fail("Duplicate import attribute");
        keys.push_back(key);
        next();
        expect(":");
        if (tok().t != TK_STR) unexpected();
        if (key == u"type") type = *tok().str;
        next();
        if (!eat(",")) break;
      }
      expect("}");
    }
    return request(specifier, defer, type);
  }
  // An exported or imported name: an identifier (any word) or a string.
  bool module_name(std::u16string& out, bool& was_string) {
    was_string = tok().t == TK_STR;
    if (tok().t == TK_STR) {
      out = *tok().str;
      for (std::size_t i = 0; i < out.size(); i++) {  // a lone surrogate is not a name
        bool hi = out[i] >= 0xD800 && out[i] <= 0xDBFF, lo = out[i] >= 0xDC00 && out[i] <= 0xDFFF;
        if (hi && i + 1 < out.size() && out[i + 1] >= 0xDC00 && out[i + 1] <= 0xDFFF) i++;
        else if (hi || lo) fail("Module export name must be well-formed Unicode");
      }
    } else if (tok().t == TK_ID && tok().head() != '#') {
      out = utf8_to_utf16(tok().text);
    } else {
      unexpected();
      return false;
    }
    next();
    return true;
  }
  Node* import_decl() {
    int at = tok().line;
    next();
    Node* none = mk(N_EMPTY, at);
    if (tok().t == TK_STR) {
      from_clause();
      semicolon();
      return none;
    }
    std::vector<ModuleImport> got;
    auto add = [&](std::string_view local, const std::u16string& name) {
      ModuleImport m;
      m.local = utf8_to_utf16(local);
      m.name = name;
      m.line = at;
      for (auto& o : got)
        if (o.local == m.local) fail("Identifier '" + std::string(local) + "' has already been declared");
      got.push_back(m);
    };
    bool more_after = true;
    bool defer = is_kw("defer") && peek_is("*");  // import defer * as ns: evaluated when first used
    if (defer) next();
    if (tok().t == TK_ID && !is("{") && !is("*")) {
      add(binding_name(), u"default");
      more_after = eat(",");
    }
    if (more_after) {
      if (eat("*")) {
        if (!eat_kw("as")) unexpected();
        add(binding_name(), kNamespace);
      } else if (eat("{")) {
        while (more("}")) {
          std::u16string name;
          bool str = false;
          Token first = tok();
          if (!module_name(name, str)) break;
          if (eat_kw("as")) {
            add(binding_name(), name);
          } else {
            if (str || first.escaped || reserved(first.text)) unexpected();
            check_name(first.text, true);
            add(first.text, name);
          }
          if (!eat(",")) break;
        }
        expect("}");
      } else {
        unexpected();
      }
    }
    if (!eat_kw("from")) unexpected();
    int r = from_clause(defer);
    semicolon();
    for (auto& m : got) {
      m.request = r;
      ast.imports.push_back(m);
    }
    return none;
  }
  void add_export(const std::u16string& exported, const std::u16string& local, const std::u16string& name, int req, int at) {
    if (!exported.empty())
      for (auto& e : ast.exports)
        if (e.exported == exported) fail("Duplicate export of '" + utf16_to_utf8(exported) + "'");
    ModuleExport e;
    e.exported = exported;
    e.local = local;
    e.name = name;
    e.request = req;
    e.line = at;
    ast.exports.push_back(e);
  }
  Node* export_decl() {
    int at = tok().line;
    next();
    if (eat("*")) {
      std::u16string as;
      bool str = false;
      bool named = eat_kw("as") && module_name(as, str);
      if (!eat_kw("from")) unexpected();
      int r = from_clause();
      semicolon();
      add_export(named ? as : u"", u"", kNamespace, r, at);
      return mk(N_EMPTY, at);
    }
    if (eat("{")) {
      struct Spec {
        std::u16string local, exported;
        bool local_is_string, bad_local;
      };
      std::vector<Spec> specs;
      while (more("}")) {
        Spec s;
        bool str = false;
        Token first = tok();
        if (!module_name(s.local, s.local_is_string)) break;
        s.bad_local = first.t == TK_ID && (reserved(first.text) || strict_reserved(first.text) || same(first.text, "await"));
        s.exported = s.local;
        if (eat_kw("as") && !module_name(s.exported, str)) break;
        specs.push_back(s);
        if (!eat(",")) break;
      }
      expect("}");
      if (eat_kw("from")) {
        int r = from_clause();
        for (auto& s : specs) add_export(s.exported, u"", s.local, r, at);
      } else {
        for (auto& s : specs) {
          if (s.local_is_string || s.bad_local) fail("Unexpected export of '" + utf16_to_utf8(s.local) + "'");
          add_export(s.exported, s.local, u"", -1, at);
        }
      }
      semicolon();
      return mk(N_EMPTY, at);
    }
    if (eat_kw("default")) {
      bool async_fn = is_kw("async") && peek().t == TK_ID && same(peek().text, "function") && !peek().nl;
      if (is_kw("function") || async_fn) {
        Node* n = mk(N_FUNCDECL, at);
        if (async_fn) next();
        next();
        n->a = function(async_fn ? FF_ASYNC : 0, false);
        if (n->a->s.empty()) n->a->s = u"%default";
        add_export(u"default", n->a->s, u"", -1, at);
        return n;
      }
      Node* v = mk(N_VAR, at);
      Node* d = mk(N_DECL, at);
      if (is_kw("class")) {
        Node* c = class_(false);
        if (!c->s.empty()) {  // a class declaration under its own name
          Node* n = mk(N_CLASSDECL, at);
          n->a = c;
          add_export(u"default", c->s, u"", -1, at);
          return n;
        }
        v->op = 'l';
        d->b = c;
      } else {
        v->op = 'c';
        bool save = no_in;
        no_in = false;
        d->b = assign();
        no_in = save;
        semicolon();
      }
      d->a = ident("%default", at);
      v->k.push_back(d);
      add_export(u"default", u"%default", u"", -1, at);
      return v;
    }
    // export of a declaration: its names
    Node* s = statement();
    std::vector<std::u16string> names;
    if (s->t == N_VAR) {
      for (Node* d : s->k) binding_names(d->a, names);
    } else if (s->t == N_FUNCDECL || s->t == N_CLASSDECL) {
      names.push_back(s->a->s);
    } else if (!failed()) {
      fail("Unexpected token after export");
    }
    for (auto& name : names) add_export(name, name, u"", -1, at);
    return s;
  }
  // The identifiers a binding pattern declares.
  static void binding_names(Node* t, std::vector<std::u16string>& out) {
    if (!t) return;
    switch (t->t) {
      case N_IDENT: out.push_back(t->s); break;
      case N_ASSIGN: binding_names(t->a, out); break;
      case N_SPREAD: binding_names(t->a, out); break;
      case N_ARRAY:
        for (Node* e : t->k) binding_names(e, out);
        break;
      case N_OBJECT:
        for (Node* pr : t->k) binding_names(pr->b, out);
        break;
      default: break;
    }
  }

  Node* program() {
    Node* b = mk(N_BLOCK);
    strict = strict || use_strict_ahead(0);
    while (!failed() && !eof()) {
      if (module && tok().t == TK_ID && !tok().escaped && same(tok().text, "import") && !peek_is("(") && !peek_is(".")) b->k.push_back(import_decl());
      else if (module && tok().t == TK_ID && !tok().escaped && same(tok().text, "export")) b->k.push_back(export_decl());
      else b->k.push_back(statement());
    }
    if (using_kind && !module && !failed()) fail("Using declarations are not allowed at the top level of a script");
    if (using_kind && !failed()) {
      wrap_using(b, using_kind);
      b->flags = b->k[1]->a->flags = 1;
    }
    ast.strict = strict;
    return b;
  }

  // An assignment target, wherever a pattern puts it: never import.meta, nor eval / arguments in strict code.
  void check_target(Node* t) {
    if (!t) return;
    switch (t->t) {
      case N_IDENT:
        if (t->s == u"%meta") fail("Invalid left-hand side in assignment");
        else if (strict && (t->s == u"eval" || t->s == u"arguments")) fail("Unexpected eval or arguments in strict mode");
        break;
      case N_ASSIGN:
      case N_SPREAD: check_target(t->a); break;
      case N_ARRAY:
        for (Node* e : t->k) {
          if (e && e->t == N_SPREAD && (e->flags & 2)) fail("Rest element must be last element");
          check_target(e);
        }
        break;
      case N_OBJECT:
        for (Node* pr : t->k) {
          if (pr->op == PK_SPREAD && (pr != t->k.back() || (pr->flags & PF_SHORTHAND))) fail("Rest element must be last element");
          check_target(pr->t == N_SPREAD ? pr : pr->b);
        }
        break;
      default: break;
    }
  }

  // `let` where only a statement may stand is the identifier: `let x` on one line then lacks its semicolon.
  bool let_declaration_ahead() { return is_kw("let") && (peek_is("[") || ((peek().t == TK_ID || peek_is("{")) && !peek().nl)); }

  // The statement that is the body of an if, a loop or a label: not a lexical declaration.
  Node* embedded(bool if_body) {
    if (let_declaration_ahead()) fail("Lexical declaration cannot appear in a single-statement context");
    if (is_kw("let") && !failed() && (peek().t == TK_ID || peek_is("{"))) {  // let, a line break, and the next statement
      if (strict) fail("Unexpected strict mode reserved word");
      Node* n = mk(N_EXPR, tok().line);
      n->a = ident("let", tok().line);
      next();
      return n;
    }
    if (using_ahead(p) || (is_kw("await") && (ctx & FF_ASYNC) && !peek().nl && using_ahead(p + 1))) fail("Lexical declaration cannot appear in a single-statement context");
    if (is_kw("class") || is_kw("const") || (is_kw("let") && peek_is("[")) || (is_kw("async") && peek().t == TK_ID && same(peek().text, "function") && !peek().nl)) {
      fail("Lexical declaration cannot appear in a single-statement context");
    } else if (is_kw("function") && (strict || !if_body || peek_is("*"))) {
      fail("In strict mode code, functions can only be declared at top level or inside a block");
    }
    bool labeled = peek_is(":");
    Node* s = statement();
    if (labeled) {
      Node* inner = s;
      while (inner && inner->t == N_LABELED) inner = inner->a;
      if (inner && inner->t == N_FUNCDECL) fail("In sloppy mode code, a labelled function can only be declared at top level or inside a block");
    }
    if (s->t != N_FUNCDECL) return s;
    Node* b = mk(N_BLOCK, s->line);  // if (x) function f() {} declares f as a block of its own would
    b->k.push_back(s);
    return b;
  }

  // WRAP false: the caller looks at the statements first, then calls wrap_using with *KIND.
  Node* block(bool wrap = true, int* kind = nullptr) {
    Node* b = mk(N_BLOCK);
    int outer = using_kind;
    using_kind = 0;
    expect("{");
    while (more("}")) b->k.push_back(statement());
    expect("}");
    if (kind) *kind = using_kind;
    if (wrap) wrap_using(b, using_kind);
    using_kind = outer;
    return b;
  }

  Node* statement() {
    Depth d(*this);
    if (failed()) return mk(N_EMPTY);
    Token& t = tok();
    int line = t.line;
    if (t.t == TK_PUNCT) {
      if (same(t.text, "{")) return block();
      if (same(t.text, ";")) {
        next();
        return mk(N_EMPTY, line);
      }
    } else if (t.t == TK_ID && !t.escaped) {
      std::string_view w = t.text;
      if (using_ahead(p) || (same(w, "await") && (ctx & FF_ASYNC) && !peek().nl && using_ahead(p + 1))) {
        bool await = same(w, "await");
        if (await) next();
        Node* v = using_decl(await);
        semicolon();
        return v;
      }
      if (same(w, "var") || same(w, "const") || (same(w, "let") && (peek().t == TK_ID || peek_is("[") || peek_is("{")))) {
        Node* v = var_decl();
        semicolon();
        return v;
      }
      if (same(w, "function")) {
        Node* n = mk(N_FUNCDECL, line);
        next();
        n->a = function(0, true);
        return n;
      }
      if (same(w, "async") && peek().t == TK_ID && same(peek().text, "function") && !peek().nl) {
        Node* n = mk(N_FUNCDECL, line);
        next();
        next();
        n->a = function(FF_ASYNC, true);
        return n;
      }
      if (same(w, "class")) {
        Node* n = mk(N_CLASSDECL, line);
        n->a = class_(true);
        return n;
      }
      if (same(w, "if")) {
        Node* n = mk(N_IF, line);
        next();
        expect("(");
        n->a = expr();
        expect(")");
        n->b = embedded(true);
        if (eat_kw("else")) n->c = embedded(true);
        return n;
      }
      if (same(w, "for")) return for_();
      if (same(w, "while")) {
        Node* n = mk(N_WHILE, line);
        next();
        expect("(");
        n->a = expr();
        expect(")");
        n->b = embedded(false);
        return n;
      }
      if (same(w, "do")) {
        Node* n = mk(N_DOWHILE, line);
        next();
        n->b = embedded(false);
        if (!eat_kw("while")) unexpected();
        expect("(");
        n->a = expr();
        expect(")");
        eat(";");
        return n;
      }
      if (same(w, "break") || same(w, "continue")) {
        Node* n = mk(same(w, "break") ? N_BREAK : N_CONTINUE, line);
        next();
        if (tok().t == TK_ID && !tok().nl && !reserved(tok().text)) {
          n->s = utf8_to_utf16(tok().text);
          n->flags = 1;
          next();
        }
        semicolon();
        return n;
      }
      if (same(w, "throw")) {
        Node* n = mk(N_THROW, line);
        next();
        if (tok().nl) fail("Illegal newline after throw");
        n->a = expr();
        semicolon();
        return n;
      }
      if (same(w, "try")) {
        Node* n = mk(N_TRY, line);
        next();
        n->a = block();
        if (eat_kw("catch")) {
          if (eat("(")) {
            n->b = binding_target();
            expect(")");
          }
          n->c = block();
        }
        if (eat_kw("finally")) n->d = block();
        if (!n->c && !n->d) fail("Missing catch or finally after try");
        return n;
      }
      if (same(w, "switch")) {
        Node* n = mk(N_SWITCH, line);
        next();
        expect("(");
        n->a = expr();
        expect(")");
        expect("{");
        int outer_kind = using_kind;
        using_kind = 0;
        while (more("}")) {
          Node* c = mk(N_CASE);
          if (eat_kw("case")) c->a = expr();
          else if (!eat_kw("default")) unexpected();
          else {
            for (Node* seen : n->k)
              if (!seen->a) fail("More than one default clause in switch statement");
          }
          expect(":");
          while (more("}") && !is_kw("case") && !is_kw("default")) c->k.push_back(statement());
          n->k.push_back(c);
        }
        if (using_kind) fail("Using declarations are not allowed in a switch case");
        using_kind = outer_kind;
        expect("}");
        return n;
      }
      if (same(w, "debugger")) {
        next();
        semicolon();
        return mk(N_EMPTY, line);
      }
      if (same(w, "import") && !peek_is("(") && !peek_is(".")) {
        fail(module ? "An import declaration can only be used at the top level of a module" : "Cannot use import statement outside a module");
        return mk(N_EMPTY);
      }
      if (same(w, "export")) {
        fail(module ? "An export declaration can only be used at the top level of a module" : "Unexpected token 'export' outside a module");
        return mk(N_EMPTY);
      }
      if (same(w, "with")) {
        if (strict) fail("Strict mode code may not include a with statement");
        Node* n = mk(N_WITH, line);
        next();
        expect("(");
        n->a = expr();
        expect(")");
        n->b = embedded(false);
        return n;
      }
      if (static_block && same(w, "return")) fail("Illegal return statement");
      if (same(w, "return")) {
        Node* n = mk(N_RETURN, line);
        next();
        if (!is(";") && !is("}") && !eof() && !tok().nl) n->a = expr();
        semicolon();
        return n;
      }
    }
    if (t.t == TK_ID) {
      std::string_view w = t.text;
      if (peek_is(":") && !reserved(w)) {
        bool na = no_arguments;
        no_arguments = false;
        if (w[0] == '#') unexpected();
        check_name(w, false);  // yield and await are not labels where they are operators
        no_arguments = na;
        Node* n = mk(N_LABELED, line);
        n->s = utf8_to_utf16(w);
        next();
        next();
        if (is_kw("class") || is_kw("const") || let_declaration_ahead() || (is_kw("async") && peek().t == TK_ID && same(peek().text, "function") && !peek().nl))
          fail("Lexical declaration cannot appear in a single-statement context");
        else if (is_kw("function") && (strict || peek_is("*"))) fail("In strict mode code, functions can only be declared at top level or inside a block");
        if (using_ahead(p) || (is_kw("await") && (ctx & FF_ASYNC) && !peek().nl && using_ahead(p + 1))) fail("Lexical declaration cannot appear in a single-statement context");
        n->a = statement();
        return n;
      }
    }
    Node* n = mk(N_EXPR, line);
    n->a = expr();
    semicolon();
    return n;
  }

  Node* binding_target() {
    if (is("[") || is("{")) {
      Node* t = primary();
      check_target(t);
      return t;
    }
    int line = tok().line;
    return ident(binding_name(), line);
  }

  // `var`, `let` or `const` and its declarators (no semicolon).
  Node* var_decl() {
    Node* v = mk(N_VAR);
    v->op = same(tok().text, "var") ? 'v' : same(tok().text, "let") ? 'l' : 'c';
    next();
    do {
      Node* d = mk(N_DECL);
      d->a = binding_target();
      if (eat("=")) d->b = assign();
      v->k.push_back(d);
    } while (!failed() && eat(","));
    return v;
  }

  Node* for_() {
    int line = tok().line;
    next();
    bool await = (ctx & FF_ASYNC) && eat_kw("await");
    if (await && module && !fn_depth && !arrow_depth) ast.has_tla = true;
    expect("(");
    Node* init = nullptr;
    bool save = no_in;
    no_in = true;
    // for (using x of e) S is for (const %v of e) { using x = %v; S }; for (using x = e; ...) S is { using x = e; for (; ...) S }
    Node* use = nullptr;
    int outer_kind = using_kind;
    if (using_ahead(p) || (is_kw("await") && (ctx & FF_ASYNC) && !peek().nl && using_ahead(p + 1, true))) {
      bool aw = is_kw("await");
      if (aw) next();
      if (aw && module && !fn_depth && !arrow_depth) ast.has_tla = true;
      if (toks[p + 2 < toks.size() ? p + 2 : p].t == TK_ID && toks[p + 2 < toks.size() ? p + 2 : p].text == "of") {
        next();
        std::string_view name = binding_name();
        using_kind = 0;
        use = mk(N_VAR, line);
        use->op = 'c';
        Node* d = mk(N_DECL, line);
        d->a = ident(name, line);
        d->b = helper_call(aw ? "usingAddAsync" : "usingAdd", {ident("%u", line), ident("%v", line)});
        use->k.push_back(d);
        use->flags = aw ? 2 : 1;
        init = mk(N_VAR, line);
        init->op = 'c';
        Node* v = mk(N_DECL, line);
        v->a = ident("%v", line);
        init->k.push_back(v);
      } else {
        using_kind = 0;
        use = using_decl(aw);
        use->flags = using_kind;
        using_kind = 0;
      }
    }
    if (use) {
    } else if (is(";")) {
    } else if (is_kw("var") || is_kw("const") || (is_kw("let") && ((peek().t == TK_ID && !(!strict && !peek().escaped && same(peek().text, "in"))) || peek_is("[") || peek_is("{")))) {
      init = var_decl();
    } else {
      if (!await && is_kw("async") && peek().t == TK_ID && same(peek().text, "of") && !peek_is("=>", 2)) fail("The left-hand side of a for-of loop may not be 'async'");
      init = expr();
    }
    no_in = save;
    if (init && (is_kw("of") || is_kw("in"))) {
      Node* n = mk(is_kw("of") ? N_FOROF : N_FORIN, line);
      if (await && is_kw("in")) fail("A for await loop takes 'of'");
      n->flags = await && is_kw("of");
      next();
      if (init->t == N_VAR && (init->k.size() != 1 || (init->k[0]->b && (n->t == N_FOROF || strict || init->op != 'v' || init->k[0]->a->t != N_IDENT)))) fail("Invalid left-hand side in for-loop");
      if (init->t != N_VAR && call_target(init)) {
        init->flags |= 2;
      } else if (init->t != N_VAR) {
        if (init->t != N_IDENT && init->t != N_MEMBER && init->t != N_INDEX && init->t != N_OBJECT && init->t != N_ARRAY) fail("Invalid left-hand side in for-loop");
        check_target(init);
      }
      n->a = init;
      n->b = n->t == N_FOROF ? assign() : expr();
      expect(")");
      n->c = embedded(false);
      if (use) {
        Node* b = mk(N_BLOCK, line);
        b->k.push_back(use);
        b->k.push_back(n->c);
        n->d = use->k[0]->a;  // its name is in its dead zone in the iterable's expression
        wrap_using(b, use->flags);
        n->c = b;
        using_kind = outer_kind;
      }
      return n;
    }
    if ((use && init) || await) fail("Invalid left-hand side in for-loop");
    Node* n = mk(N_FOR, line);
    n->a = init;
    expect(";");
    if (!is(";")) n->b = expr();
    expect(";");
    if (!is(")")) n->c = expr();
    expect(")");
    n->d = embedded(false);
    if (use) {
      Node* b = mk(N_BLOCK, line);
      b->k.push_back(use);
      b->k.push_back(n);
      wrap_using(b, use->flags);
      using_kind = outer_kind;
      return b;
    }
    return n;
  }

  // ---- functions and classes ----

  void params(Node* fn) {
    expect("(");
    while (more(")")) {
      Node* pm = mk(N_PARAM);
      if (eat("...")) pm->flags = 1;
      pm->a = binding_target();
      if (eat("=")) {
        if (pm->flags & 1) fail("Rest parameter may not have a default initializer");
        pm->b = assign();
      }
      fn->k.push_back(pm);
      if (pm->flags & 1) {
        if (!is(")")) fail("Rest parameter must be last formal parameter");
        break;
      }
      if (!eat(",")) break;
    }
    expect(")");
  }

  // The parameters and the body of a function whose flags are set; the early errors that need both.
  void fn_rest(Node* fn) {
    int save_ctx = ctx, save_depth = fn_depth;
    bool save_strict = strict, save_args = no_arguments, save_sp = super_prop, save_sc = super_call;
    bool save_block = static_block;
    ctx = fn->flags & (FF_GENERATOR | FF_ASYNC);
    fn_depth++;
    no_arguments = static_block = false;
    super_prop = fn->flags & (FF_METHOD | FF_CLASS_CTOR);
    super_call = (fn->flags & FF_CLASS_CTOR) && (fn->flags & FF_DERIVED);
    bool outer_eval = saw_eval;
    saw_eval = false;
    in_params = ctx != 0;
    params(fn);
    in_params = false;
    if (saw_eval) fn->flags |= FF_EVAL_PARAMS;
    saw_eval = false;
    bool directive = is("{") && use_strict_ahead(p + 1);
    if (directive) strict = true;
    body(fn);
    if (saw_eval) fn->flags |= FF_EVAL_BODY;
    saw_eval = outer_eval;
    params_check(fn, directive);
    ctx = save_ctx;
    fn_depth = save_depth;
    strict = save_strict;
    no_arguments = save_args;
    static_block = save_block;
    super_prop = save_sp;
    super_call = save_sc;
  }

  // The early errors of a parameter list, once the body's strictness is known (`strict` is the function's).
  void params_check(Node* fn, bool directive) {
    bool simple = true;
    std::vector<std::u16string> names;
    for (Node* pm : fn->k) {
      simple &= pm->a->t == N_IDENT && !pm->b && !(pm->flags & 1);
      bound_names(pm->a, names);
    }
    if (directive && !simple) return fail("Illegal 'use strict' directive in function with non-simple parameter list");
    bool unique = strict || !simple || (fn->flags & (FF_ARROW | FF_METHOD | FF_CLASS_CTOR));
    for (std::size_t x = 0; x < names.size(); x++) {
      std::string n8 = utf16_to_utf8(names[x]);
      if (strict && (strict_reserved(n8) || n8 == "eval" || n8 == "arguments")) return fail("Unexpected eval or arguments in strict mode");
      for (std::size_t y = 0; unique && y < x; y++)
        if (names[x] == names[y]) return fail("Duplicate parameter name not allowed in this context");
    }
    if (strict && !fn->s.empty()) {
      std::string n8 = utf16_to_utf8(fn->s);
      if (strict_reserved(n8) || n8 == "eval" || n8 == "arguments") fail("Unexpected eval or arguments in strict mode");
    }
  }

  void body(Node* fn) {
    bool save = no_in;
    no_in = false;
    int kind = 0;
    fn->a = block(false, &kind);
    no_in = save;
    if (strict) fn->flags |= FF_STRICT;
    wrap_using(fn->a, kind);
  }

  // After the `function` keyword.
  Node* function(int flags, bool need_name) {
    Node* fn = mk(N_FUNC);
    fn->flags = flags;
    std::size_t back = (flags & FF_ASYNC) ? 2 : 1;  // `async function` or `function` came just before
    if (p >= back) fn->src_pos = toks[p - back].pos;
    if (eat("*")) fn->flags |= FF_GENERATOR;
    bool block = static_block;
    if (!need_name) static_block = false;  // an expression's name is its own: `await` may be one in a static block
    int outer_ctx = ctx;
    if (!need_name) ctx = fn->flags & (FF_GENERATOR | FF_ASYNC);  // as is `yield` or `await`, unless the function is of the kind
    if (tok().t == TK_ID && !is("(")) fn->s = utf8_to_utf16(binding_name());
    else if (need_name) unexpected();
    ctx = outer_ctx;
    static_block = block;
    fn_rest(fn);
    span_end(fn);
    return fn;
  }

  // Ends a function's source text at the token just taken.
  void span_end(Node* fn) {
    fn->src_end = p > 0 ? toks[p - 1].end : -1;
    if (fn->src_end < 0 || failed()) fn->src_pos = -1;
  }

  // START: the token the member began with (after `static`).
  Node* method(int flags, std::size_t start) {
    Node* fn = mk(N_FUNC);
    fn->flags = flags | FF_METHOD;
    fn->src_pos = toks[start].pos;
    fn_rest(fn);
    span_end(fn);
    return fn;
  }

  // A getter takes no parameter, a setter exactly one.
  void accessor_check(Node* prop) {
    if (prop->op == PK_GET && !prop->b->k.empty()) fail("Getter must not have any formal parameters");
    if (prop->op == PK_SET && (prop->b->k.size() != 1 || (prop->b->k[0]->flags & 1))) fail("Setter must have exactly one formal parameter");
  }

  // The `async` and `*` before a method's name: FF_ASYNC and FF_GENERATOR.
  int method_prefix() {
    int flags = 0;
    if (modifier("async") && !peek().nl) {
      next();
      flags |= FF_ASYNC;
    }
    if (eat("*")) flags |= FF_GENERATOR;
    return flags;
  }

  // A property name of an object literal or class member into PROP (a: key; PF_COMPUTED).
  void prop_name(Node* prop) {
    Token& t = tok();
    if (t.t == TK_ID && t.head() == '#' && !(prop->flags & PF_PRIVATE)) fail("Unexpected private name: only a class has private members");
    if (t.t == TK_ID || t.t == TK_STR) {
      Node* k = mk(N_STR);
      k->s = t.t == TK_ID ? utf8_to_utf16(t.text) : *t.str;
      prop->a = k;
      next();
    } else if (t.t == TK_NUM) {
      Node* k = mk(N_NUM);
      k->num = t.num;
      if (t.big) k->flags = 1, k->s = utf8_to_utf16(t.text);
      prop->a = k;
      prop->flags |= PF_COMPUTED;
      next();
    } else if (eat("[")) {
      bool save = no_in;
      no_in = false;
      prop->a = assign();
      no_in = save;
      prop->flags |= PF_COMPUTED;
      expect("]");
    } else {
      unexpected();
      prop->a = mk(N_STR);
    }
  }

  // `get` / `set` / `static` / `async` here is a modifier, not the member's own name.
  template <std::size_t N>
  bool modifier(const char (&kw)[N]) {
    if (!is_kw(kw)) return false;
    Token& n = peek();
    if (n.nl && n.t == TK_PUNCT && same(n.text, "*") && !same(kw, "static")) return false;
    return !(n.t == TK_PUNCT && (same(n.text, "(") || same(n.text, ",") || same(n.text, ":") || same(n.text, "}") || same(n.text, "=") || same(n.text, ";")));
  }

  Node* class_(bool need_name) {
    Node* c = mk(N_CLASS);
    int class_pos = tok().pos;
    next();
    struct Restore {
      Parser& P;
      bool strict, args, sp, sc;
      int depth, ctx;
      ~Restore() { P.strict = strict, P.no_arguments = args, P.super_prop = sp, P.super_call = sc, P.fn_depth = depth, P.ctx = ctx; }
    } restore{*this, strict, no_arguments, super_prop, super_call, fn_depth, ctx};
    strict = true;
    std::vector<std::pair<std::u16string, int>> privates;  // name -> 1 method or field, 2 getter, 4 setter, +8 static
    bool have_ctor = false;
    if (tok().t == TK_ID && !is_kw("extends")) c->s = utf8_to_utf16(binding_name());
    else if (need_name) unexpected();
    if (eat_kw("extends")) c->a = lhs();
    expect("{");
    while (more("}")) {
      if (eat(";")) continue;
      Node* m = mk(N_PROP);
      if (modifier("static")) {
        next();
        m->flags |= PF_STATIC;
      }
      if ((m->flags & PF_STATIC) && is("{")) {
        m->op = PK_STATIC_BLOCK;
        bool save = no_in, save_args = no_arguments, save_sp = super_prop, save_sc = super_call;
        int save_ctx = ctx;
        no_in = false;
        bool save_block = static_block;
        no_arguments = super_prop = static_block = true;
        super_call = false;
        ctx = 0;
        fn_depth++;
        m->b = block();
        fn_depth--;
        no_in = save;
        no_arguments = save_args;
        static_block = save_block;
        super_prop = save_sp;
        super_call = save_sc;
        ctx = save_ctx;
        c->k.push_back(m);
        continue;
      }
      std::size_t mstart = p;
      int prefix = method_prefix();
      m->op = PK_METHOD;
      if (prefix) {
      } else if (modifier("get")) m->op = PK_GET, next();
      else if (modifier("set")) m->op = PK_SET, next();
      if (tok().t == TK_ID && tok().head() == '#') {
        if (same(tok().text, "#constructor")) fail("Classes may not have a private field named '#constructor'");
        m->flags |= PF_PRIVATE;
      }
      prop_name(m);
      if (m->flags & PF_PRIVATE) {
        int kind = (m->op == PK_GET ? 2 : m->op == PK_SET ? 4 : 1) | (m->flags & PF_STATIC ? 8 : 0);
        for (auto& pn : privates)
          if (pn.first == m->a->s) {
            bool pair = ((pn.second | kind) & 7) == 6 && (pn.second & 8) == (kind & 8) && !(pn.second & kind & 6);
            if (!pair) fail("Identifier '" + utf16_to_utf8(m->a->s) + "' has already been declared");
            pn.second |= kind;
            kind = 0;
          }
        if (kind) privates.push_back({m->a->s, kind});
      }
      if (!is("(")) {
        if (m->op != PK_METHOD || prefix) {
          unexpected();
          break;
        }
        m->op = PK_FIELD;
        if (!(m->flags & (PF_COMPUTED | PF_PRIVATE)) && (m->a->s == u"constructor" || ((m->flags & PF_STATIC) && m->a->s == u"prototype"))) fail("Classes may not have a field named '" + utf16_to_utf8(m->a->s) + "'");
        if (eat("=")) {
          bool save = no_in, save_args = no_arguments, save_sp = super_prop, save_sc = super_call;
          int save_ctx = ctx;
          no_in = false;
          no_arguments = super_prop = true;
          super_call = false;
          ctx = 0;
          fn_depth++;
          m->b = assign();
          fn_depth--;
          no_in = save;
          no_arguments = save_args;
          super_prop = save_sp;
          super_call = save_sc;
          ctx = save_ctx;
        }
        semicolon();
        c->k.push_back(m);
        continue;
      }
      bool is_ctor = m->op == PK_METHOD && !(m->flags & (PF_STATIC | PF_COMPUTED)) && m->a->s == u"constructor";
      if (is_ctor && prefix) fail("Class constructor may not be a generator or an async method");
      bool named_ctor = !(m->flags & (PF_STATIC | PF_COMPUTED | PF_PRIVATE)) && m->a->s == u"constructor";
      if (named_ctor && m->op != PK_METHOD) fail("Class constructor may not be an accessor");
      if (is_ctor && have_ctor) fail("A class may only have one constructor");
      have_ctor |= is_ctor;
      if ((m->flags & PF_STATIC) && !(m->flags & (PF_COMPUTED | PF_PRIVATE)) && m->a->s == u"prototype") fail("Classes may not have a static property named 'prototype'");
      m->b = method(FF_STRICT | prefix | (is_ctor ? FF_CLASS_CTOR | (c->a ? FF_DERIVED : 0) : 0), mstart);
      accessor_check(m);
      if (is_ctor) {
        m->b->flags &= ~FF_METHOD;
        m->b->flags |= FF_CLASS_CTOR;
        c->b = m->b;
      } else {
        c->k.push_back(m);
      }
    }
    expect("}");
    if (!c->b) {
      // The default constructor: `constructor() {}`, or `constructor(...args) { super(...args); }`.
      Node* fn = mk(N_FUNC, c->line);
      fn->flags = FF_CLASS_CTOR | FF_STRICT | (c->a ? FF_DERIVED : 0);
      fn->a = mk(N_BLOCK, c->line);
      if (c->a) {
        Node* pm = mk(N_PARAM, c->line);
        pm->flags = 1;
        pm->a = ident("args", c->line);
        fn->k.push_back(pm);
        Node* call = mk(N_CALL, c->line);
        call->a = mk(N_SUPER, c->line);
        Node* sp = mk(N_SPREAD, c->line);
        sp->flags = 1;  // the arguments as they are: not iterated
        sp->a = ident("args", c->line);
        call->k.push_back(sp);
        Node* st = mk(N_EXPR, c->line);
        st->a = call;
        fn->a->k.push_back(st);
      }
      c->b = fn;
    }
    c->b->s = c->s;
    c->b->src_pos = class_pos;  // a class's text is its constructor's
    span_end(c->b);
    return c;
  }

  // ---- expressions ----

  Node* expr() {
    Node* e = assign();
    if (!is(",")) return e;
    Node* s = mk(N_SEQ, e->line);
    s->k.push_back(e);
    while (!failed() && eat(",")) s->k.push_back(assign());
    return s;
  }

  // The token after the parenthesis matching the `(` at P is `=>`.
  bool arrow_ahead() {
    if (!tok().match) return false;
    const Token& after = toks[p + static_cast<std::size_t>(tok().match) + 1];
    return after.t == TK_PUNCT && after.text == "=>" && !after.nl;
  }

  Node* arrow(Node* fn) {
    if (tok().nl) fail("Unexpected line terminator before =>");
    expect("=>");
    fn->flags |= FF_ARROW;
    arrow_depth++;
    int save_ctx = ctx;
    bool save_strict = strict;
    ctx = fn->flags & FF_ASYNC;
    bool save_block = static_block;
    static_block = false;
    bool directive = is("{") && use_strict_ahead(p + 1), outer_eval = saw_eval;
    saw_eval = false;
    if (is("{")) {
      if (directive) strict = true;
      body(fn);
    } else {
      bool save = no_in;
      fn->a = assign();
      no_in = save;
      fn->flags |= FF_EXPR_BODY;
    }
    if (saw_eval) fn->flags |= FF_EVAL_BODY;
    saw_eval = outer_eval;
    params_check(fn, directive);
    ctx = save_ctx;
    static_block = save_block;
    strict = save_strict;
    arrow_depth--;
    span_end(fn);
    return fn;
  }

  static int assign_op(std::string_view t) {
    if (t.back() != '=') return -1;
    static const struct {
      const char* s;
      int op;
    } ops[] = {{"=", 0},      {"+=", O_ADD},  {"-=", O_SUB},  {"*=", O_MUL},   {"/=", O_DIV},   {"%=", O_MOD}, {"**=", O_POW}, {"&=", O_BAND},
               {"|=", O_BOR}, {"^=", O_BXOR}, {"<<=", O_SHL}, {">>=", O_SHR}, {">>>=", O_USHR}, {"&&=", '&'}, {"||=", '|'},   {"?\?=", '?'}};
    for (auto& o : ops)
      if (t == o.s) return o.op;
    return -1;
  }

  Node* assign() {
    Depth d(*this);
    if (failed()) return mk(N_EMPTY);
    if (tok().t == TK_ID && !reserved(tok().text)) {
      if (peek_is("=>") && !peek().nl) {
        Node* fn = mk(N_FUNC);
        fn->src_pos = tok().pos;
        check_name(tok().text, true);
        Node* pm = mk(N_PARAM);
        pm->a = ident(tok().text, tok().line);
        fn->k.push_back(pm);
        next();
        return arrow(fn);
      }
    }
    if (is_kw("async") && !peek().nl) {
      if (peek().t == TK_ID && !reserved(peek().text) && peek_is("=>", 2) && !peek(2).nl) {
        int start = tok().pos;
        next();
        Node* fn = mk(N_FUNC);
        fn->src_pos = start;
        fn->flags = FF_ASYNC;
        if (same(tok().text, "await")) fail("'await' is reserved inside an async function");
        check_name(tok().text, true);
        Node* pm = mk(N_PARAM);
        pm->a = ident(tok().text, tok().line);
        fn->k.push_back(pm);
        next();
        return arrow(fn);
      }
      if (peek_is("(")) {
        p++;
        bool ahead = arrow_ahead();
        p--;
        if (ahead) {
          int start = tok().pos;
          next();
          Node* fn = mk(N_FUNC);
          fn->src_pos = start;
          fn->flags = FF_ASYNC;
          int save = ctx;
          ctx = FF_ASYNC;
          bool outer_eval = saw_eval;
          saw_eval = false;
          params(fn);
          if (saw_eval) fn->flags |= FF_EVAL_PARAMS;
          saw_eval = outer_eval;
          ctx = save;
          return arrow(fn);
        }
      }
    }
    if ((ctx & FF_GENERATOR) && is_kw("yield")) {
      if (in_params) fail("Yield expression not allowed in formal parameter");
      Node* n = mk(N_YIELD);
      next();
      bool operand = !tok().nl && !eof() && !is(")") && !is("]") && !is("}") && !is(",") && !is(";") && !is(":") && !is_kw("in") && !is_kw("of");
      if (operand) {
        if (eat("*")) n->flags = 1;
        n->a = assign();
      }
      return n;
    }
    if (is("(") && arrow_ahead()) {
      Node* fn = mk(N_FUNC);
      fn->src_pos = tok().pos;
      bool outer = in_params;  // an arrow's parameters take no await or yield expression of the function around it
      in_params = in_params || (ctx & (FF_ASYNC | FF_GENERATOR)) != 0;
      bool outer_eval = saw_eval;
      saw_eval = false;
      params(fn);
      if (saw_eval) fn->flags |= FF_EVAL_PARAMS;
      saw_eval = outer_eval;
      in_params = outer;
      return arrow(fn);
    }
    Node* lhs = cond();
    if (tok().t != TK_PUNCT) return lhs;
    int op = assign_op(tok().text);
    if (op < 0) return lhs;
    check_target(lhs);
    bool pattern = lhs->t == N_OBJECT || lhs->t == N_ARRAY;
    bool named = lhs != last_paren;
    if (call_target(lhs) && op != '&' && op != '|' && op != '?') {
      next();
      assign();
      return lhs;
    }
    if (!(lhs->t == N_IDENT || lhs->t == N_MEMBER || lhs->t == N_INDEX || (pattern && op == 0))) {
      fail("Invalid left-hand side in assignment");
      return lhs;
    }
    Node* n = mk(N_ASSIGN, lhs->line);
    n->op = op;
    next();
    n->a = lhs;
    n->flags = named ? 0 : 1;
    n->b = assign();
    return n;
  }

  // Annex B: in sloppy code f() = v is no early error: the call is made, then a ReferenceError is thrown.
  bool call_target(Node*& t) {
    if (strict || t->t != N_CALL || t->a->t == N_SUPER) return false;
    Node* n = mk(N_SEQ, t->line);
    n->k.push_back(t);
    n->k.push_back(helper_call("badTarget", {}));
    t = n;
    return true;
  }

  Node* cond() {
    Node* c = binary(0);
    if (!is("?")) return c;
    Node* n = mk(N_COND, c->line);
    next();
    n->a = c;
    bool save = no_in;
    no_in = false;
    n->b = assign();
    no_in = save;
    expect(":");
    n->c = assign();
    return n;
  }

  // The precedence of the binary operator at the current token (0: none) and its Tok.
  int binop(int& op) {
    Token& t = tok();
    if (t.t == TK_ID) {
      if (same(t.text, "instanceof")) return op = O_INSTANCEOF, 8;
      if (same(t.text, "in") && !no_in) return op = O_IN, 8;
      return 0;
    }
    if (t.t != TK_PUNCT) return 0;
    struct Entry {
      std::uint8_t prec = 0;
      int op = 0;
    };
    struct Table {
      Entry e[kPunctCount + 1];
      constexpr Table() {
        const struct {
          std::string_view s;
          int prec, op;
        } ops[] = {{"??", 1, '?'},     {"||", 2, '|'},    {"&&", 3, '&'},    {"|", 4, O_BOR},   {"^", 5, O_BXOR},  {"&", 6, O_BAND},
               {"==", 7, O_EQ},    {"!=", 7, O_NE},   {"===", 7, O_SEQ}, {"!==", 7, O_SNE}, {"<", 8, O_LT},    {">", 8, O_GT},
               {"<=", 8, O_LE},    {">=", 8, O_GE},   {"<<", 9, O_SHL},  {">>", 9, O_SHR},  {">>>", 9, O_USHR}, {"+", 10, O_ADD},
               {"-", 10, O_SUB},   {"*", 11, O_MUL},  {"/", 11, O_DIV},  {"%", 11, O_MOD},  {"**", 12, O_POW}};
        for (auto& o : ops) e[punct_id(o.s)] = {static_cast<std::uint8_t>(o.prec), o.op};
      }
    };
    static constexpr Table table;
    const Entry& e = table.e[t.punct];
    op = e.op;
    return e.prec;
  }

  Node* binary(int minprec) {
    if (minprec > 8 && tok().t == TK_ID && tok().head() == '#') unexpected();  // #x in o is a relational expression
    Node* left = unary();
    if (left == last_paren && left->t == N_LOGICAL) left->flags |= 1;  // in parentheses
    int mixed = 0;  // 1 a ?? in this chain, 2 a || or &&, outside parentheses
    for (;;) {
      int op = 0;
      int prec = binop(op);
      if (!prec || prec < minprec || failed()) return left;
      int line = tok().line;
      next();
      Node* right = binary(prec == 12 ? prec : prec + 1);
      if (prec <= 3) {
        auto logical = [&](Node* x) { return x->t == N_LOGICAL && x != last_paren && !(x->flags & 1) ? (x->op == '?' ? 1 : 2) : 0; };
        mixed |= (op == '?' ? 1 : 2) | logical(right) | logical(left);
        if (mixed == 3) fail("Cannot mix ?? with || or && without parentheses");
        if (right == last_paren) right->flags |= right->t == N_LOGICAL;
      }
      Node* n = mk(op < 256 ? N_LOGICAL : N_BINARY, line);
      n->op = op;
      n->a = left;
      n->b = right;
      left = n;
    }
  }

  Node* unary() {
    Depth d(*this);
    if (failed()) return mk(N_EMPTY);
    Token& t = tok();
    int op = 0;
    if (t.t == TK_PUNCT) {
      if (same(t.text, "!")) op = O_NOT;
      else if (same(t.text, "-")) op = O_NEG;
      else if (same(t.text, "+")) op = O_PLUS;
      else if (same(t.text, "~")) op = O_BNOT;
      else if (same(t.text, "++") || same(t.text, "--")) {
        Node* n = mk(N_UPDATE);
        n->op = t.head();
        n->flags = 1;
        next();
        n->a = unary();
        if (call_target(n->a)) return n->a;
        if (n->a->t != N_IDENT && n->a->t != N_MEMBER && n->a->t != N_INDEX) fail("Invalid left-hand side expression in prefix operation");
        check_target(n->a);
        return n;
      }
    } else if (t.t == TK_ID) {
      if (same(t.text, "typeof")) op = O_TYPEOF;
      else if (same(t.text, "void")) op = O_VOID;
      else if (same(t.text, "delete")) op = O_DELETE;
    }
    if (op) {
      Node* n = mk(N_UNARY);
      n->op = op;
      next();
      n->a = unary();
      if (is("**")) fail("Unary operator used immediately before exponentiation expression. Parenthesis must be used to disambiguate operator precedence");
      if (op == O_DELETE) {
        Node* t = n->a->t == N_OPTCHAIN ? n->a->a : n->a;
        if (strict && n->a->t == N_IDENT) fail("Delete of an unqualified identifier in strict mode.");
        if (t->t == N_INDEX && (t->flags & 2)) fail("Private fields can not be deleted");
      }
      return n;
    }
    if ((ctx & FF_ASYNC) && is_kw("await")) {
      if (in_params) fail("Illegal await-expression in formal parameters of async function");
      if (module && !fn_depth && !arrow_depth) ast.has_tla = true;
      Node* n = mk(N_AWAIT);
      next();
      n->a = unary();
      if (is("**")) fail("Unary operator used immediately before exponentiation expression. Parenthesis must be used to disambiguate operator precedence");
      return n;
    }
    Node* e = lhs();
    if ((is("++") || is("--")) && !tok().nl) {
      if (call_target(e)) return next(), e;
      if (e->t != N_IDENT && e->t != N_MEMBER && e->t != N_INDEX) fail("Invalid left-hand side expression in postfix operation");
      check_target(e);
      Node* n = mk(N_UPDATE, e->line);
      n->op = tok().head();
      next();
      n->a = e;
      return n;
    }
    return e;
  }

  void arguments(Node* call) {
    bool save = no_in;
    no_in = false;
    expect("(");
    while (more(")")) {
      if (is("...")) {
        Node* sp = mk(N_SPREAD);
        next();
        sp->a = assign();
        call->k.push_back(sp);
      } else {
        call->k.push_back(assign());
      }
      if (!eat(",")) break;
    }
    expect(")");
    no_in = save;
  }

  Node* suffixes(Node* e, bool calls) {
    bool chain = false;
    for (;;) {
      if (failed()) break;
      int line = tok().line;
      if (is(".") || is("?.")) {
        bool opt = is("?.");
        next();
        if (opt && (is("(") || is("["))) {
          if (is("(")) {
            if (!calls) {
              fail("Invalid optional chain from new expression");
              break;
            }
            Node* n = mk(N_CALL, line);
            n->a = e;
            n->flags = 1;
            arguments(n);
            e = n;
          } else {
            Node* n = mk(N_INDEX, line);
            next();
            n->a = e;
            n->flags = 1;
            bool save = no_in;
            no_in = false;
            n->b = expr();
            no_in = save;
            expect("]");
            e = n;
          }
        } else {
          if (tok().t != TK_ID) {
            unexpected();
            break;
          }
          if (tok().head() == '#') {
            if (e->t == N_SUPER) fail("Unexpected private field");
            Node* n = mk(N_INDEX, line);
            n->a = e;
            n->b = ident(tok().text, line);
            n->flags = 2 | (opt ? 1 : 0);
            next();
            e = n;
            chain |= opt;
            continue;
          }
          Node* n = mk(N_MEMBER, line);
          n->a = e;
          n->s = utf8_to_utf16(tok().text);
          n->flags = opt;
          next();
          e = n;
        }
        chain |= opt;
      } else if (is("[")) {
        Node* n = mk(N_INDEX, line);
        next();
        n->a = e;
        bool save = no_in;
        no_in = false;
        n->b = expr();
        no_in = save;
        expect("]");
        e = n;
      } else if (is("(") && calls) {
        saw_eval |= e->t == N_IDENT && e->s == u"eval" && e != last_paren;
        Node* n = mk(N_CALL, line);
        n->a = e;
        arguments(n);
        e = n;
      } else if (tok().t == TK_TEMPLATE) {
        ast.has_tagged = true;
        Node* n = mk(N_TAGGED, line);
        n->a = e;
        if (chain) fail("Invalid tagged template on optional chain");
        tagged_template = true;
        n->b = primary();
        e = n;
      } else {
        break;
      }
    }
    if (chain) {
      Node* n = mk(N_OPTCHAIN, e->line);
      n->a = e;
      return n;
    }
    return e;
  }

  Node* new_() {
    Node* n = mk(N_NEW);
    next();
    if (is(".")) {
      next();
      if (!is_kw("target")) unexpected();
      if (!fn_depth) fail("new.target expression is not allowed here");
      next();
      n->t = N_NEWTARGET;
      return n;
    }
    if (is_kw("import") && !(peek_is(".") && same(peek(2).text, "meta"))) fail("Cannot use new with import");
    Node* callee = is_kw("new") ? new_() : primary();
    n->a = suffixes(callee, false);
    if (is("?.")) fail("Invalid optional chain from new expression");
    if (is("(")) arguments(n);
    return n;
  }

  Node* lhs() { return suffixes(is_kw("new") ? new_() : primary(), true); }

  Node* primary() {
    Depth d(*this);
    if (failed()) return mk(N_EMPTY);
    Token& t = tok();
    int line = t.line;
    switch (t.t) {
      case TK_NUM: {
        if (strict && t.legacy) fail("Octal literals are not allowed in strict mode.");
        Node* n = mk(N_NUM);
        n->num = t.num;
        if (t.big) n->flags = 1, n->s = utf8_to_utf16(t.text);
        next();
        return n;
      }
      case TK_STR: {
        if (strict && t.legacy) fail("Octal escape sequences are not allowed in strict mode.");
        Node* n = mk(N_STR);
        n->s = *t.str;
        n->flags = 1;  // a string literal (a directive when it is a statement)
        next();
        return n;
      }
      case TK_TEMPLATE: {
        Node* n = mk(N_TEMPLATE);
        n->strs = t.tpl->strs;
        n->strs.insert(n->strs.end(), t.tpl->raws.begin(), t.tpl->raws.end());
        Token::Template* tpl = t.tpl;
        bool tagged = tagged_template, any_bad = false;
        tagged_template = false;
        for (bool b : tpl->bad) any_bad |= b;
        if (any_bad && !tagged) fail("Invalid escape sequence in template");
        if (any_bad)  // a third set of strings: "x" for a cooked string that is undefined
          for (bool b : tpl->bad) n->strs.push_back(b ? u"x" : u"");
        next();
        bool save = no_in;
        no_in = false;
        for (auto& e : tpl->exprs) {
          if (failed()) break;
          std::size_t at = p;
          toks.swap(e);
          p = 0;
          n->k.push_back(expr());
          if (!failed() && !eof()) unexpected();
          toks.swap(e);
          p = failed() ? toks.size() - 1 : at;
        }
        no_in = save;
        return n;
      }
      case TK_REGEX: {
        Node* n = mk(N_REGEX);
        n->s = *t.str;
        n->strs.push_back(utf8_to_utf16(t.text));
        next();
        return n;
      }
      case TK_ID: {
        std::string_view w = t.text;
        if (same(w, "import") && !t.escaped && (peek_is("(") || peek_is("."))) {
          int at = t.line;
          next();
          if (eat(".")) {
            if ((is_kw("source") || is_kw("defer")) && peek_is("(")) {
              // import.source(x) has no source to give
              bool source = is_kw("source");
              next();
              next();
              bool save = no_in;
              no_in = false;
              std::vector<Node*> args;
              args.push_back(assign());
              no_in = save;
              expect(")");
              return helper_call(source ? "dynImportSource" : "dynImportDefer", args, 2);
            }
            if (!is_kw("meta")) unexpected();
            if (!module) fail("Cannot use 'import.meta' outside a module");
            next();
            return ident("%meta", at);
          }
          next();
          bool save = no_in;
          no_in = false;
          std::vector<Node*> args;
          args.push_back(assign());
          if (eat(",") && !is(")")) {
            args.push_back(assign());
            eat(",");
          }
          no_in = save;
          expect(")");
          return helper_call("dynImport", args, 2);
        }
        if (t.escaped && reserved(w)) {
          fail("Keyword must not contain escaped characters");
          return mk(N_EMPTY);
        }
        if (same(w, "this")) return next(), mk(N_THIS, line);
        if (same(w, "null")) return next(), mk(N_NULL, line);
        if (same(w, "true")) return next(), mk(N_TRUE, line);
        if (same(w, "false")) return next(), mk(N_FALSE, line);
        if (same(w, "super")) {
          next();
          if (!is("(") && !is(".") && !is("[")) unexpected();
          if (is("(") ? !super_call : !super_prop) fail("'super' keyword unexpected here");
          return mk(N_SUPER, line);
        }
        if (same(w, "function")) {
          next();
          return function(0, false);
        }
        if (same(w, "class")) return class_(false);
        if (same(w, "async") && !t.escaped && peek().t == TK_ID && same(peek().text, "function") && !peek().nl) {
          next();
          next();
          return function(FF_ASYNC, false);
        }
        if (reserved(w)) {  // also one written with an escape: only a property name may be that
          unexpected();
          return mk(N_EMPTY);
        }
        check_name(w, false);
        Node* n = ident(w, line);
        next();
        if (w[0] == '#' && !(is_kw("in") && !no_in)) unexpected();
        return n;
      }
      case TK_PUNCT: {
        if (same(t.text, "(")) {
          next();
          bool save = no_in;
          no_in = false;
          Node* e = expr();
          no_in = save;
          expect(")");
          last_paren = e;
          // A parenthesized object or array literal is not an assignment pattern.
          if (e->t == N_OBJECT || e->t == N_ARRAY || e->t == N_ASSIGN) {
            Node* s = mk(N_SEQ, e->line);
            s->k.push_back(e);
            return s;
          }
          return e;
        }
        if (same(t.text, "[")) {
          Node* n = mk(N_ARRAY);
          next();
          bool save = no_in;
          no_in = false;
          while (more("]")) {
            if (is(",")) {
              next();
              n->k.push_back(nullptr);
              continue;
            }
            if (is("...")) {
              Node* sp = mk(N_SPREAD);
              next();
              sp->a = assign();
              if (is(",")) sp->flags |= 2;  // no pattern: a rest element ends one
              n->k.push_back(sp);
            } else {
              n->k.push_back(assign());
            }
            if (!eat(",")) break;
          }
          no_in = save;
          expect("]");
          return n;
        }
        if (same(t.text, "{")) {
          Node* n = mk(N_OBJECT);
          next();
          bool save = no_in;
          no_in = false;
          while (more("}")) {
            Node* pr = mk(N_PROP);
            std::size_t mstart = p;
            if (eat("...")) {
              pr->op = PK_SPREAD;
              pr->b = assign();
              if (is(",")) pr->flags |= PF_SHORTHAND;  // no pattern: a rest element ends one
            } else if (int prefix = method_prefix()) {
              pr->op = PK_METHOD;
              prop_name(pr);
              pr->b = method(prefix, mstart);
            } else if (modifier("get") || modifier("set")) {
              pr->op = is_kw("get") ? PK_GET : PK_SET;
              next();
              prop_name(pr);
              pr->b = method(0, mstart);
              accessor_check(pr);
            } else {
              bool id = tok().t == TK_ID;
              std::string_view name = tok().t == TK_ID ? tok().text : std::string_view();
              int kline = tok().line;
              prop_name(pr);
              if (is("(")) {
                pr->op = PK_METHOD;
                pr->b = method(0, mstart);
              } else if (eat(":")) {
                pr->b = assign();
              } else if (id && !name.empty() && !(pr->flags & PF_COMPUTED) && !reserved(name)) {
                check_name(name, false);
                pr->flags |= PF_SHORTHAND;
                pr->b = ident(name, kline);
                if (is("=")) {  // `{a = 1}`: only meaningful as a pattern
                  Node* as = mk(N_ASSIGN, kline);
                  next();
                  as->a = pr->b;
                  as->b = assign();
                  pr->b = as;
                }
              } else {
                unexpected();
              }
            }
            n->k.push_back(pr);
            if (!eat(",")) break;
          }
          no_in = save;
          expect("}");
          return n;
        }
        break;
      }
      default: break;
    }
    unexpected();
    return mk(N_EMPTY);
  }
};

}  // namespace

void parse_program(std::string_view src, Ast& ast, const ParseContext& where) {
  Lexer lx;
  lx.src = src;
  lx.module = where.module;
  lx.run();
  if (!lx.err.empty()) {
    ast.error = lx.err;
    ast.error_line = lx.err_line;
    return;
  }
  Parser P(ast, std::move(lx.toks));
  P.strict = where.strict || where.module;
  P.module = where.module;
  if (where.module) P.ctx = FF_ASYNC;  // await is an operator at a module's top level
  ast.is_module = where.module;
  P.fn_depth = where.in_function ? 1 : 0;
  P.super_prop = where.super_prop;
  P.super_call = where.super_call;
  P.no_arguments = where.no_arguments;
  P.c_origin = StateImpl::c_here();
  P.c_stack = where.c_stack;
  ast.root = P.program();
}

}  // namespace js
}  // namespace nfcast
