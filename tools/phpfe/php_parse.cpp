// The lexer and parser of the PHP front end (php_ast.hpp). PHP 8.3's grammar for the subset of docs/notes/php-pathb.md:
// operator precedence as in the manual's table (with PHP 8's "." below "<<" and ">>"), double-quoted strings and heredocs
// with simple and complex interpolation, the casts, and the statements with their alternative forms left out.
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

#include "php_ast.hpp"

extern "C" {
#include "runtime/phprt.h"
}

namespace php {

constexpr int kCoalesceOp = 100;  // AssignOp's op for the null-coalescing assignment

void refuse(const std::string &what, int line) {
  throw Refused("refused: " + what + " (line " + std::to_string(line) + ")");
}

namespace {

[[noreturn]] void syntax(const std::string &what, int line) {
  throw SyntaxError("syntax error: " + what + " (line " + std::to_string(line) + ")");
}

std::string lower(std::string s) {
  for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// ------------------------------------------------------------------------------------------------ tokens

enum class TK { Var, Ident, Int, Float, Str, Template, Op, Html, Cast, End };

// A piece of an interpolated string: literal bytes, or an expression's source (kind 1: a simple "$name[...]" form, kind
// 2: a "{$...}" form), parsed as PHP code by the parser.
struct Part {
  int kind;
  std::string text;
};

struct Token {
  TK k;
  std::string s;  // Var name, Ident, Op text, Str bytes, Cast type
  long long ival = 0;
  double dval = 0;
  std::vector<Part> parts;
  int line = 0;
};

bool ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || (c & 0x80); }
bool ident_char(char c) { return ident_start(c) || std::isdigit(static_cast<unsigned char>(c)); }

class Lexer {
 public:
  Lexer(const std::string &src, bool php_mode, int line) : s_(src), line_(line), in_php_(php_mode) {}

  std::vector<Token> run() {
    std::vector<Token> out;
    for (;;) {
      Token t = next();
      out.push_back(t);
      if (t.k == TK::End) break;
    }
    return out;
  }

 private:
  const std::string &s_;
  std::size_t i_ = 0;
  int line_;
  bool in_php_;

  char at(std::size_t k) const { return k < s_.size() ? s_[k] : '\0'; }
  char cur() const { return at(i_); }
  bool starts(const char *p) const { return s_.compare(i_, std::strlen(p), p) == 0; }
  void adv(std::size_t n = 1) {
    for (std::size_t k = 0; k < n && i_ < s_.size(); ++k)
      if (s_[i_++] == '\n') ++line_;
  }

  Token make(TK k, std::string s = "") {
    Token t;
    t.k = k;
    t.s = std::move(s);
    t.line = line_;
    return t;
  }

  Token html() {
    std::size_t start = i_;
    std::size_t open = s_.find("<?php", i_);
    std::size_t end = open == std::string::npos ? s_.size() : open;
    Token t = make(TK::Html, s_.substr(start, end - start));
    adv(end - start);
    if (open != std::string::npos) {
      adv(5);
      in_php_ = true;
    }
    return t;
  }

  void skip_space() {
    for (;;) {
      char c = cur();
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        adv();
      } else if (c == '#' && at(i_ + 1) == '[') {
        refuse("attributes", line_);
      } else if (c == '#' || (c == '/' && at(i_ + 1) == '/')) {
        while (i_ < s_.size() && cur() != '\n' && !starts("?>")) adv();
      } else if (c == '/' && at(i_ + 1) == '*') {
        std::size_t e = s_.find("*/", i_ + 2);
        if (e == std::string::npos) syntax("unterminated comment", line_);
        adv(e + 2 - i_);
      } else {
        return;
      }
    }
  }

  Token next() {
    if (!in_php_) {
      if (i_ >= s_.size()) return make(TK::End);
      return html();
    }
    skip_space();
    if (i_ >= s_.size()) return make(TK::End);
    if (starts("?>")) {
      adv(2);
      if (cur() == '\n') adv();
      else if (cur() == '\r' && at(i_ + 1) == '\n') adv(2);
      in_php_ = false;
      return make(TK::Op, ";");
    }
    char c = cur();
    if (c == '$' && ident_start(at(i_ + 1))) {
      adv();
      std::size_t st = i_;
      while (ident_char(cur())) adv();
      return make(TK::Var, s_.substr(st, i_ - st));
    }
    if (c == '$') refuse("variable variables", line_);
    if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && std::isdigit(static_cast<unsigned char>(at(i_ + 1)))))
      return number();
    if (c == '\\' && ident_start(at(i_ + 1))) refuse("namespaces", line_);
    if (ident_start(c)) {
      std::size_t st = i_;
      while (ident_char(cur())) adv();
      if (cur() == '\\') refuse("namespaces", line_);
      return make(TK::Ident, s_.substr(st, i_ - st));
    }
    if (c == '\'') return single_quoted();
    if (c == '"') return double_quoted();
    if (c == '`') refuse("shell execution (backticks)", line_);
    if (starts("<<<")) return heredoc();
    if (c == '(') {
      // A cast: ( type ) with optional blanks.
      std::size_t k = i_ + 1;
      while (at(k) == ' ' || at(k) == '\t') ++k;
      std::size_t st = k;
      while (std::isalpha(static_cast<unsigned char>(at(k)))) ++k;
      std::string word = lower(s_.substr(st, k - st));
      while (at(k) == ' ' || at(k) == '\t') ++k;
      static const std::set<std::string> casts = {"int", "integer", "float", "double", "string", "bool", "boolean",
                                                  "array", "object", "unset", "binary", "real"};
      if (at(k) == ')' && casts.count(word)) {
        adv(k + 1 - i_);
        return make(TK::Cast, word);
      }
    }
    static const char *ops[] = {"<<=", ">>=", "**=", "...", "<=>", "===", "!==", "?\?=", "?->", "**", "++", "--", "->",
                                "=>", "::", "==", "!=", "<>", "<=", ">=", "&&", "||", "??", "+=", "-=", "*=", "/=",
                                ".=", "%=", "&=", "|=", "^=", "<<", ">>", "+", "-", "*", "/", "%", "=", "<", ">", "!",
                                ".", "(", ")", "[", "]", "{", "}", ",", ";", "?", ":", "&", "|", "^", "~", "@"};
    for (const char *op : ops) {
      if (starts(op)) {
        Token t = make(TK::Op, op);
        adv(std::strlen(op));
        if (t.s == "<>") t.s = "!=";
        return t;
      }
    }
    syntax(std::string("unexpected character '") + c + "'", line_);
  }

  Token number() {
    std::size_t st = i_;
    std::string digits;
    int base = 10;
    bool is_float = false;
    if (cur() == '0' && (at(i_ + 1) == 'x' || at(i_ + 1) == 'X')) {
      base = 16;
      adv(2);
      while (std::isxdigit(static_cast<unsigned char>(cur())) || cur() == '_') {
        if (cur() != '_') digits += cur();
        adv();
      }
    } else if (cur() == '0' && (at(i_ + 1) == 'b' || at(i_ + 1) == 'B')) {
      base = 2;
      adv(2);
      while (cur() == '0' || cur() == '1' || cur() == '_') {
        if (cur() != '_') digits += cur();
        adv();
      }
    } else if (cur() == '0' && (at(i_ + 1) == 'o' || at(i_ + 1) == 'O')) {
      base = 8;
      adv(2);
      while ((cur() >= '0' && cur() <= '7') || cur() == '_') {
        if (cur() != '_') digits += cur();
        adv();
      }
    } else {
      while (std::isdigit(static_cast<unsigned char>(cur())) || cur() == '_') {
        if (cur() != '_') digits += cur();
        adv();
      }
      if (cur() == '.' && std::isdigit(static_cast<unsigned char>(at(i_ + 1)))) {
        is_float = true;
        digits += '.';
        adv();
        while (std::isdigit(static_cast<unsigned char>(cur())) || cur() == '_') {
          if (cur() != '_') digits += cur();
          adv();
        }
      } else if (cur() == '.' && !(at(i_ + 1) == '.' || at(i_ + 1) == '=')) {
        // "1." is a float
        is_float = true;
        adv();
      }
      if ((cur() == 'e' || cur() == 'E') &&
          (std::isdigit(static_cast<unsigned char>(at(i_ + 1))) ||
           ((at(i_ + 1) == '+' || at(i_ + 1) == '-') && std::isdigit(static_cast<unsigned char>(at(i_ + 2)))))) {
        is_float = true;
        digits += 'e';
        adv();
        if (cur() == '+' || cur() == '-') {
          digits += cur();
          adv();
        }
        while (std::isdigit(static_cast<unsigned char>(cur()))) {
          digits += cur();
          adv();
        }
      }
      if (!is_float && digits.size() > 1 && digits[0] == '0') base = 8;
    }
    (void)st;
    Token t = make(TK::Int);
    if (is_float) {
      t.k = TK::Float;
      t.dval = std::strtod(digits.c_str(), nullptr);
      return t;
    }
    errno = 0;
    unsigned long long v = std::strtoull(digits.empty() ? "0" : digits.c_str(), nullptr, base);
    if (errno == ERANGE || v > 9223372036854775807ull) {
      // An integer literal that does not fit is a float.
      t.k = TK::Float;
      double d = 0;
      if (base == 10) d = std::strtod(digits.c_str(), nullptr);
      else for (char ch : digits) d = d * base + (std::isdigit(static_cast<unsigned char>(ch)) ? ch - '0' : (std::tolower(ch) - 'a' + 10));
      t.dval = d;
      return t;
    }
    t.ival = static_cast<long long>(v);
    return t;
  }

  Token single_quoted() {
    Token t = make(TK::Str);
    adv();
    std::string out;
    for (;;) {
      if (i_ >= s_.size()) syntax("unterminated string", t.line);
      char c = cur();
      if (c == '\'') {
        adv();
        break;
      }
      if (c == '\\' && (at(i_ + 1) == '\'' || at(i_ + 1) == '\\')) {
        out += at(i_ + 1);
        adv(2);
        continue;
      }
      out += c;
      adv();
    }
    t.s = out;
    return t;
  }

  static void put_utf8(std::string &out, unsigned long cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  // The body of a double-quoted string or a heredoc, from `body` (already cut out), into parts. QUOTE: \" is an escape.
  std::vector<Part> interpolate(const std::string &b, bool quote, int line) {
    std::vector<Part> parts;
    std::string lit;
    auto flush = [&]() {
      if (!lit.empty()) parts.push_back(Part{0, lit});
      lit.clear();
    };
    for (std::size_t k = 0; k < b.size();) {
      char c = b[k];
      if (c == '\\' && k + 1 < b.size()) {
        char e = b[k + 1];
        switch (e) {
          case 'n': lit += '\n'; k += 2; continue;
          case 't': lit += '\t'; k += 2; continue;
          case 'r': lit += '\r'; k += 2; continue;
          case 'v': lit += '\v'; k += 2; continue;
          case 'e': lit += '\x1b'; k += 2; continue;
          case 'f': lit += '\f'; k += 2; continue;
          case '\\': lit += '\\'; k += 2; continue;
          case '$': lit += '$'; k += 2; continue;
          case '"':
            if (quote) {
              lit += '"';
              k += 2;
              continue;
            }
            break;
          case 'x':
            if (k + 2 < b.size() && std::isxdigit(static_cast<unsigned char>(b[k + 2]))) {
              std::size_t j = k + 2;
              int v = 0;
              while (j < b.size() && j < k + 4 && std::isxdigit(static_cast<unsigned char>(b[j])))
                v = v * 16 + (std::isdigit(static_cast<unsigned char>(b[j])) ? b[j] - '0' : std::tolower(b[j]) - 'a' + 10), ++j;
              lit += static_cast<char>(v);
              k = j;
              continue;
            }
            break;
          case 'u':
            if (k + 2 < b.size() && b[k + 2] == '{') {
              std::size_t j = b.find('}', k + 3);
              if (j == std::string::npos) syntax("invalid UTF-8 codepoint escape sequence", line);
              put_utf8(lit, std::strtoul(b.substr(k + 3, j - k - 3).c_str(), nullptr, 16));
              k = j + 1;
              continue;
            }
            break;
          default:
            if (e >= '0' && e <= '7') {
              std::size_t j = k + 1;
              int v = 0;
              while (j < b.size() && j < k + 4 && b[j] >= '0' && b[j] <= '7') v = v * 8 + (b[j] - '0'), ++j;
              lit += static_cast<char>(v & 0xFF);
              k = j;
              continue;
            }
            break;
        }
        lit += c;
        ++k;
        continue;
      }
      if (c == '$' && k + 1 < b.size() && ident_start(b[k + 1])) {
        flush();
        std::size_t j = k + 1;
        while (j < b.size() && ident_char(b[j])) ++j;
        if (j < b.size() && b[j] == '[') {
          // $name[offset]: a bare word is a string key, a number an integer, $var a variable.
          std::size_t e = b.find(']', j);
          if (e == std::string::npos) syntax("unterminated offset in string", line);
          std::string off = b.substr(j + 1, e - j - 1);
          std::string code = b.substr(k, j - k) + "[";
          if (!off.empty() && (ident_start(off[0]))) {
            code += "'" + off + "'";
          } else {
            code += off;
          }
          code += "]";
          parts.push_back(Part{1, code});
          k = e + 1;
          continue;
        }
        if (j + 1 < b.size() && b[j] == '-' && b[j + 1] == '>' && j + 2 < b.size() && ident_start(b[j + 2]))
          refuse("property access in a string", line);
        parts.push_back(Part{1, b.substr(k, j - k)});
        k = j;
        continue;
      }
      if (c == '{' && k + 1 < b.size() && b[k + 1] == '$') {
        flush();
        int depth = 0;
        std::size_t j = k;
        for (; j < b.size(); ++j) {
          if (b[j] == '{') ++depth;
          else if (b[j] == '}' && --depth == 0) break;
          else if (b[j] == '\'' || b[j] == '"') {
            char q = b[j];
            for (++j; j < b.size() && b[j] != q; ++j)
              if (b[j] == '\\') ++j;
          }
        }
        if (j >= b.size()) syntax("unterminated {$ in string", line);
        parts.push_back(Part{2, b.substr(k + 1, j - k - 1)});
        k = j + 1;
        continue;
      }
      if (c == '$' && k + 1 < b.size() && b[k + 1] == '{') refuse("${...} interpolation", line);
      lit += c;
      ++k;
    }
    flush();
    return parts;
  }

  Token templ(const std::vector<Part> &parts, int line) {
    Token t = make(TK::Template);
    t.line = line;
    bool all_lit = true;
    for (const Part &p : parts)
      if (p.kind != 0) all_lit = false;
    if (all_lit) {
      t.k = TK::Str;
      for (const Part &p : parts) t.s += p.text;
      return t;
    }
    t.parts = parts;
    return t;
  }

  Token double_quoted() {
    int line = line_;
    adv();
    std::size_t st = i_;
    for (;;) {
      if (i_ >= s_.size()) syntax("unterminated string", line);
      if (cur() == '\\') {
        adv(2);
        continue;
      }
      if (cur() == '"') break;
      adv();
    }
    std::string body = s_.substr(st, i_ - st);
    adv();
    return templ(interpolate(body, true, line), line);
  }

  Token heredoc() {
    int line = line_;
    adv(3);
    while (cur() == ' ' || cur() == '\t') adv();
    bool nowdoc = false, quoted = false;
    if (cur() == '\'') {
      nowdoc = true;
      adv();
    } else if (cur() == '"') {
      quoted = true;
      adv();
    }
    std::size_t st = i_;
    while (ident_char(cur())) adv();
    std::string id = s_.substr(st, i_ - st);
    if (id.empty()) syntax("heredoc without an identifier", line);
    if (nowdoc || quoted) adv();
    if (cur() == '\r') adv();
    if (cur() != '\n') syntax("heredoc identifier not followed by a newline", line);
    adv();
    // Lines up to the closing identifier (optionally indented, not followed by an identifier character).
    std::vector<std::string> lines;
    std::size_t indent = 0;
    for (;;) {
      if (i_ >= s_.size()) syntax("unterminated heredoc", line);
      std::size_t e = s_.find('\n', i_);
      if (e == std::string::npos) e = s_.size();
      std::string ln = s_.substr(i_, e - i_);
      std::size_t ws = 0;
      while (ws < ln.size() && (ln[ws] == ' ' || ln[ws] == '\t')) ++ws;
      if (ln.compare(ws, id.size(), id) == 0 && (ws + id.size() >= ln.size() || !ident_char(ln[ws + id.size()]))) {
        indent = ws;
        adv(ws + id.size());
        break;
      }
      lines.push_back(ln);
      adv(e - i_ + (e < s_.size() ? 1 : 0));
    }
    std::string body;
    for (std::size_t k = 0; k < lines.size(); ++k) {
      std::string ln = lines[k];
      if (!ln.empty() && ln.back() == '\r') ln.pop_back();
      std::size_t cut = 0;
      while (cut < indent && cut < ln.size() && (ln[cut] == ' ' || ln[cut] == '\t')) ++cut;
      if (cut < indent && cut < ln.size()) syntax("invalid body indentation level in heredoc", line);
      body += ln.substr(cut);
      if (k + 1 < lines.size()) body += '\n';
    }
    if (nowdoc) {
      Token t = make(TK::Str, body);
      t.line = line;
      return t;
    }
    return templ(interpolate(body, false, line), line);
  }
};

// ------------------------------------------------------------------------------------------------ parser

class Parser {
 public:
  Parser(std::vector<Token> toks, Program *prog) : t_(std::move(toks)), prog_(prog) {}

  void program() {
    while (peek().k != TK::End) {
      if (is_ident("function") && peek(1).k == TK::Ident) {
        function_decl();
        continue;
      }
      prog_->main.push_back(statement());
    }
  }

  ExprP expression_only() {
    ExprP e = expr();
    if (peek().k != TK::End) syntax("unexpected token in an interpolated expression", peek().line);
    return e;
  }

 private:
  std::vector<Token> t_;
  std::size_t p_ = 0;
  Program *prog_;
  int fn_depth_ = 0;

  const Token &peek(std::size_t k = 0) const { return t_[std::min(p_ + k, t_.size() - 1)]; }
  const Token &take() { return t_[std::min(p_++, t_.size() - 1)]; }
  bool is_op(const char *op, std::size_t k = 0) const { return peek(k).k == TK::Op && peek(k).s == op; }
  bool is_ident(const char *w, std::size_t k = 0) const { return peek(k).k == TK::Ident && lower(peek(k).s) == w; }
  bool accept(const char *op) {
    if (is_op(op)) {
      ++p_;
      return true;
    }
    return false;
  }
  void expect(const char *op) {
    if (!accept(op)) syntax(std::string("expected '") + op + "', found '" + describe(peek()) + "'", peek().line);
  }
  static std::string describe(const Token &t) {
    switch (t.k) {
      case TK::Var: return "$" + t.s;
      case TK::End: return "end of file";
      case TK::Int: return std::to_string(t.ival);
      default: return t.s;
    }
  }
  void semicolon() {
    if (accept(";")) return;
    if (peek().k == TK::End || peek().k == TK::Html) return;  // `?>` closes the statement
    syntax("expected ';', found '" + describe(peek()) + "'", peek().line);
  }

  // ---------------------------------------------------------------- declarations

  std::string type_decl() {
    std::string ty;
    if (accept("?")) ty = "?";
    if (peek().k != TK::Ident) syntax("expected a type", peek().line);
    ty += lower(take().s);
    if (is_op("|") || (is_op("&") && peek(1).k != TK::Var)) refuse("union and intersection types", peek().line);
    return ty;
  }

  void function_decl() {
    int line = take().line;  // function
    if (fn_depth_ > 0) refuse("a function declared inside a function", line);
    if (is_op("&")) refuse("functions returning by reference", line);
    Function f;
    f.name = take().s;
    f.lname = lower(f.name);
    f.line = line;
    expect("(");
    while (!is_op(")")) {
      Param prm;
      prm.line = peek().line;
      if (peek().k == TK::Ident || is_op("?")) prm.type = type_decl();
      if (is_op("&")) refuse("by-reference parameters", peek().line);
      if (is_op("...")) refuse("variadic parameters", peek().line);
      if (peek().k != TK::Var) syntax("expected a parameter", peek().line);
      prm.name = take().s;
      if (accept("=")) prm.def = expr();
      f.params.push_back(std::move(prm));
      if (!accept(",")) break;
    }
    expect(")");
    if (accept(":")) f.ret_type = type_decl();
    expect("{");
    ++fn_depth_;
    while (!is_op("}")) {
      if (peek().k == TK::End) syntax("unterminated function body", line);
      f.body.push_back(statement());
    }
    --fn_depth_;
    expect("}");
    prog_->functions.push_back(std::move(f));
  }

  // ---------------------------------------------------------------- statements

  std::vector<StmtP> block_or_statement() {
    std::vector<StmtP> out;
    if (is_op(":")) refuse("the alternative syntax of control structures", peek().line);
    if (accept("{")) {
      while (!accept("}")) {
        if (peek().k == TK::End) syntax("unterminated block", peek().line);
        out.push_back(statement());
      }
    } else {
      out.push_back(statement());
    }
    return out;
  }

  ExprP paren_expr() {
    expect("(");
    ExprP e = expr();
    expect(")");
    return e;
  }

  StmtP statement() {
    const Token &t = peek();
    int line = t.line;
    if (t.k == TK::Html) {
      if (t.s.empty()) {
        take();
        return std::make_unique<Stmt>(SK::Nop, line);
      }
      auto s = std::make_unique<Stmt>(SK::Echo, line);
      auto e = std::make_unique<Expr>(EK::Str, line);
      e->sval = take().s;
      s->exprs.push_back(std::move(e));
      return s;
    }
    if (accept("{")) {
      auto s = std::make_unique<Stmt>(SK::Block, line);
      while (!accept("}")) {
        if (peek().k == TK::End) syntax("unterminated block", line);
        s->body.push_back(statement());
      }
      return s;
    }
    if (accept(";")) return std::make_unique<Stmt>(SK::Nop, line);
    if (t.k == TK::Ident) {
      std::string w = lower(t.s);
      if (w == "function" && peek(1).k == TK::Ident) {
        refuse("a function declared inside a block or function", line);
      }
      if (w == "echo") {
        take();
        auto s = std::make_unique<Stmt>(SK::Echo, line);
        do s->exprs.push_back(expr());
        while (accept(","));
        semicolon();
        return s;
      }
      if (w == "if") {
        take();
        auto s = std::make_unique<Stmt>(SK::If, line);
        s->exprs.push_back(paren_expr());
        s->body = block_or_statement();
        if (is_ident("elseif") || (is_ident("else") && is_ident("if", 1))) {
          if (is_ident("else")) take();
          s->els.push_back(statement_if_tail());
        } else if (is_ident("else")) {
          take();
          s->els = block_or_statement();
        }
        return s;
      }
      if (w == "while") {
        take();
        auto s = std::make_unique<Stmt>(SK::While, line);
        s->exprs.push_back(paren_expr());
        s->body = block_or_statement();
        return s;
      }
      if (w == "do") {
        take();
        auto s = std::make_unique<Stmt>(SK::DoWhile, line);
        s->body = block_or_statement();
        if (!is_ident("while")) syntax("expected 'while'", peek().line);
        take();
        s->exprs.push_back(paren_expr());
        semicolon();
        return s;
      }
      if (w == "for") {
        take();
        auto s = std::make_unique<Stmt>(SK::For, line);
        expect("(");
        auto list = [&](std::vector<ExprP> &out, const char *end) {
          if (is_op(end)) return;
          do out.push_back(expr());
          while (accept(","));
        };
        list(s->init, ";");
        expect(";");
        list(s->cond, ";");
        expect(";");
        list(s->step, ")");
        expect(")");
        s->body = block_or_statement();
        return s;
      }
      if (w == "foreach") {
        take();
        auto s = std::make_unique<Stmt>(SK::Foreach, line);
        expect("(");
        s->exprs.push_back(expr());
        if (!is_ident("as")) syntax("expected 'as'", peek().line);
        take();
        if (is_op("&")) refuse("foreach by reference", peek().line);
        ExprP first = expr();
        if (accept("=>")) {
          if (is_op("&")) refuse("foreach by reference", peek().line);
          ExprP val = expr();
          s->exprs.push_back(std::move(val));
          s->exprs.push_back(std::move(first));
        } else {
          s->exprs.push_back(std::move(first));
        }
        expect(")");
        s->body = block_or_statement();
        return s;
      }
      if (w == "switch") {
        take();
        auto s = std::make_unique<Stmt>(SK::Switch, line);
        s->exprs.push_back(paren_expr());
        expect("{");
        while (!accept("}")) {
          SwitchCase c;
          if (is_ident("case")) {
            take();
            c.match = expr();
          } else if (is_ident("default")) {
            take();
          } else {
            syntax("expected 'case' or 'default'", peek().line);
          }
          if (!accept(":")) expect(";");
          while (!is_ident("case") && !is_ident("default") && !is_op("}")) {
            if (peek().k == TK::End) syntax("unterminated switch", line);
            c.body.push_back(statement());
          }
          s->cases.push_back(std::move(c));
        }
        return s;
      }
      if (w == "break" || w == "continue") {
        take();
        auto s = std::make_unique<Stmt>(w == "break" ? SK::Break : SK::Continue, line);
        if (peek().k == TK::Int) {
          s->depth = static_cast<int>(take().ival);
          if (s->depth < 1) syntax("'" + w + "' operator accepts only positive integers", line);
        }
        semicolon();
        return s;
      }
      if (w == "return") {
        take();
        auto s = std::make_unique<Stmt>(SK::Return, line);
        if (!is_op(";") && peek().k != TK::End && peek().k != TK::Html) s->exprs.push_back(expr());
        semicolon();
        return s;
      }
      if (w == "unset" && is_op("(", 1)) {
        take();
        take();
        auto s = std::make_unique<Stmt>(SK::Unset, line);
        while (!is_op(")")) {
          s->exprs.push_back(expr());
          if (!accept(",")) break;
        }
        expect(")");
        semicolon();
        return s;
      }
      if (w == "declare") {
        take();
        expect("(");
        if (peek().k != TK::Ident || lower(peek().s) != "strict_types") refuse("declare other than strict_types", line);
        take();
        expect("=");
        if (peek().k != TK::Int) syntax("strict_types declaration must have 0 or 1 as its value", line);
        prog_->strict_types = take().ival == 1;
        expect(")");
        semicolon();
        return std::make_unique<Stmt>(SK::Nop, line);
      }
      static const std::set<std::string> refused = {
          "class", "interface", "trait", "enum", "namespace", "use", "global", "static", "try", "throw", "goto",
          "abstract", "final", "readonly", "const", "require", "require_once", "include", "include_once", "yield",
          "match", "new", "fn", "clone", "list"};
      if (refused.count(w) && !(w == "static" && is_op("::", 1))) refuse("'" + w + "'", line);
    }
    auto s = std::make_unique<Stmt>(SK::ExprS, line);
    s->exprs.push_back(expr());
    semicolon();
    return s;
  }

  // `elseif (...) ...` or `else if (...) ...` as an If inside the else branch.
  StmtP statement_if_tail() {
    int line = take().line;  // elseif / if
    auto s = std::make_unique<Stmt>(SK::If, line);
    s->exprs.push_back(paren_expr());
    s->body = block_or_statement();
    if (is_ident("elseif") || (is_ident("else") && is_ident("if", 1))) {
      if (is_ident("else")) take();
      s->els.push_back(statement_if_tail());
    } else if (is_ident("else")) {
      take();
      s->els = block_or_statement();
    }
    return s;
  }

  // ---------------------------------------------------------------- expressions

  static ExprP node(EK k, int line) { return std::make_unique<Expr>(k, line); }
  static ExprP bin(EK k, int op, ExprP a, ExprP b, int line) {
    ExprP e = node(k, line);
    e->op = op;
    e->kids.push_back(std::move(a));
    e->kids.push_back(std::move(b));
    return e;
  }

  ExprP expr() { return binary(1); }

  // Binary operators: precedence (higher binds tighter), the node, the operator, right associativity.
  struct BinOp {
    int prec;
    EK k;
    int op;
    bool right;
  };

  static bool binop(const Token &t, BinOp &out) {
    static const std::map<std::string, BinOp> sym = {
        {"??", {6, EK::Coalesce, 0, true}},      {"||", {7, EK::Or, 0, false}},
        {"&&", {8, EK::And, 0, false}},          {"|", {9, EK::Bin, PHPOP_BOR, false}},
        {"^", {10, EK::Bin, PHPOP_BXOR, false}}, {"&", {11, EK::Bin, PHPOP_BAND, false}},
        {"==", {12, EK::Bin, PHPOP_EQ, false}},  {"!=", {12, EK::Bin, PHPOP_NE, false}},
        {"===", {12, EK::Bin, PHPOP_IDENTICAL, false}}, {"!==", {12, EK::Bin, PHPOP_NOT_IDENTICAL, false}},
        {"<=>", {12, EK::Bin, PHPOP_SPACESHIP, false}}, {"<", {13, EK::Bin, PHPOP_LT, false}},
        {"<=", {13, EK::Bin, PHPOP_LE, false}},  {">", {13, EK::Bin, PHPOP_GT, false}},
        {">=", {13, EK::Bin, PHPOP_GE, false}},  {".", {14, EK::Bin, PHPOP_CONCAT, false}},
        {"<<", {15, EK::Bin, PHPOP_SL, false}},  {">>", {15, EK::Bin, PHPOP_SR, false}},
        {"+", {16, EK::Bin, PHPOP_ADD, false}},  {"-", {16, EK::Bin, PHPOP_SUB, false}},
        {"*", {17, EK::Bin, PHPOP_MUL, false}},  {"/", {17, EK::Bin, PHPOP_DIV, false}},
        {"%", {17, EK::Bin, PHPOP_MOD, false}},
    };
    if (t.k == TK::Op) {
      auto it = sym.find(t.s);
      if (it == sym.end()) return false;
      out = it->second;
      return true;
    }
    if (t.k == TK::Ident) {
      std::string w = lower(t.s);
      if (w == "or") { out = {1, EK::Or, 1, false}; return true; }
      if (w == "xor") { out = {2, EK::Xor, 0, false}; return true; }
      if (w == "and") { out = {3, EK::And, 1, false}; return true; }
      if (w == "instanceof") refuse("instanceof", t.line);
    }
    return false;
  }

  ExprP binary(int min) {
    ExprP lhs = unary();
    for (;;) {
      const Token &t = peek();
      if (t.k == TK::Op && t.s == "?" && min <= 5) {
        int line = take().line;
        ExprP e = node(EK::Ternary, line);
        e->kids.push_back(std::move(lhs));
        if (accept(":")) {
          e->kids.push_back(nullptr);
        } else {
          e->kids.push_back(binary(4));
          expect(":");
        }
        e->kids.push_back(binary(6));
        if (is_op("?")) syntax("unparenthesized nested ternary operators are not supported", peek().line);
        lhs = std::move(e);
        continue;
      }
      BinOp b;
      if (!binop(t, b) || b.prec < min) break;
      int line = take().line;
      ExprP rhs = binary(b.right ? b.prec : b.prec + 1);
      lhs = bin(b.k, b.op, std::move(lhs), std::move(rhs), line);
    }
    return lhs;
  }

  ExprP unary() {
    const Token &t = peek();
    int line = t.line;
    if (t.k == TK::Op) {
      if (t.s == "!" || t.s == "-" || t.s == "+" || t.s == "~") {
        std::string s = take().s;
        ExprP e = node(EK::Unary, line);
        e->op = s == "!" ? PHPOP_NOT : s == "-" ? PHPOP_NEG : s == "+" ? PHPOP_PLUS : PHPOP_BNOT;
        e->kids.push_back(unary());
        return e;
      }
      if (t.s == "@") {
        take();
        return unary();
      }
      if (t.s == "++" || t.s == "--") {
        std::string s = take().s;
        ExprP e = node(EK::IncDec, line);
        e->op = s == "++" ? PHPOP_PRE_INC : PHPOP_PRE_DEC;
        e->kids.push_back(postfix());
        return e;
      }
      if (t.s == "&") refuse("references", line);
    }
    if (t.k == TK::Cast) {
      std::string c = take().s;
      ExprP e = node(EK::Unary, line);
      if (c == "int" || c == "integer") e->op = PHPOP_CAST_INT;
      else if (c == "float" || c == "double" || c == "real") e->op = PHPOP_CAST_DOUBLE;
      else if (c == "string" || c == "binary") e->op = PHPOP_CAST_STRING;
      else if (c == "bool" || c == "boolean") e->op = PHPOP_CAST_BOOL;
      else if (c == "array") e->op = PHPOP_CAST_ARRAY;
      else refuse("the (" + c + ") cast", line);
      e->kids.push_back(unary());
      return e;
    }
    if (t.k == TK::Ident && lower(t.s) == "print") {
      take();
      ExprP e = node(EK::Print, line);
      e->kids.push_back(binary(5));
      return e;
    }
    ExprP base = postfix();
    if (is_op("**")) {
      int l = take().line;
      ExprP rhs = unary();  // right associative, and binds tighter than a unary minus on its left
      return bin(EK::Bin, PHPOP_POW, std::move(base), std::move(rhs), l);
    }
    return base;
  }

  static bool assignable(const Expr &e) { return e.k == EK::Var || e.k == EK::Index || e.k == EK::Array; }

  ExprP postfix() {
    ExprP e = primary();
    for (;;) {
      int line = peek().line;
      if (is_op("[")) {
        take();
        ExprP ix = node(EK::Index, line);
        ix->kids.push_back(std::move(e));
        if (is_op("]")) ix->kids.push_back(nullptr);
        else ix->kids.push_back(expr());
        expect("]");
        e = std::move(ix);
        continue;
      }
      if (is_op("{") && e->k == EK::Var) syntax("array and string offset access with curly braces", line);
      if (is_op("->") || is_op("?->")) refuse("objects (->)", line);
      if (is_op("::")) refuse("classes (::)", line);
      if (is_op("(") && e->k != EK::Call) refuse("calling a value (closures, callable strings)", line);
      if (is_op("++") || is_op("--")) {
        std::string s = take().s;
        ExprP n = node(EK::IncDec, line);
        n->op = s == "++" ? PHPOP_POST_INC : PHPOP_POST_DEC;
        n->kids.push_back(std::move(e));
        return n;
      }
      break;
    }
    // Assignment: the target is a variable, an offset, or a list [..] (destructuring).
    static const std::map<std::string, int> compound = {
        {"+=", PHPOP_ADD}, {"-=", PHPOP_SUB}, {"*=", PHPOP_MUL}, {"/=", PHPOP_DIV}, {"%=", PHPOP_MOD},
        {"**=", PHPOP_POW}, {".=", PHPOP_CONCAT}, {"&=", PHPOP_BAND}, {"|=", PHPOP_BOR}, {"^=", PHPOP_BXOR},
        {"<<=", PHPOP_SL}, {">>=", PHPOP_SR}, {"?\?=", kCoalesceOp}};
    if (peek().k == TK::Op && assignable(*e)) {
      int line = peek().line;
      if (peek().s == "=") {
        take();
        if (is_op("&")) refuse("assignment by reference", line);
        return bin(EK::Assign, 0, std::move(e), binary(4), line);
      }
      auto it = compound.find(peek().s);
      if (it != compound.end()) {
        if (e->k == EK::Array) syntax("cannot use a list in a compound assignment", line);
        take();
        return bin(EK::AssignOp, it->second, std::move(e), binary(4), line);
      }
    }
    return e;
  }

  ExprP array_literal(const char *close, int line) {
    ExprP a = node(EK::Array, line);
    while (!is_op(close)) {
      if (is_op(",")) {
        // a skipped element of a list() target
        take();
        a->kids.push_back(nullptr);
        a->keys.push_back(nullptr);
        continue;
      }
      if (is_op("...")) refuse("array unpacking (...)", peek().line);
      if (is_op("&")) refuse("references in an array", peek().line);
      ExprP v = expr();
      ExprP k;
      if (accept("=>")) {
        k = std::move(v);
        if (is_op("&")) refuse("references in an array", peek().line);
        v = expr();
      }
      a->kids.push_back(std::move(v));
      a->keys.push_back(std::move(k));
      if (!accept(",")) break;
    }
    expect(close);
    return a;
  }

  ExprP template_expr(const Token &t) {
    ExprP acc;
    for (const Part &p : t.parts) {
      ExprP e;
      if (p.kind == 0) {
        e = node(EK::Str, t.line);
        e->sval = p.text;
      } else {
        Lexer lx(p.text, true, t.line);
        Parser sub(lx.run(), prog_);
        e = sub.expression_only();
      }
      if (!acc) {
        if (p.kind != 0) {
          // "$x" is a string: concatenate with "" so the result is converted.
          ExprP empty = node(EK::Str, t.line);
          acc = bin(EK::Bin, PHPOP_CONCAT, std::move(empty), std::move(e), t.line);
        } else {
          acc = std::move(e);
        }
      } else {
        acc = bin(EK::Bin, PHPOP_CONCAT, std::move(acc), std::move(e), t.line);
      }
    }
    return acc;
  }

  ExprP primary() {
    const Token &t = peek();
    int line = t.line;
    switch (t.k) {
      case TK::Var: {
        std::string name = take().s;
        static const std::set<std::string> super = {"GLOBALS", "_GET", "_POST", "_SERVER", "_ENV", "_COOKIE",
                                                    "_FILES", "_REQUEST", "_SESSION", "this", "argv", "argc"};
        if (super.count(name)) refuse("the variable $" + name, line);
        ExprP e = node(EK::Var, line);
        e->sval = name;
        return e;
      }
      case TK::Int: {
        ExprP e = node(EK::Int, line);
        e->ival = take().ival;
        return e;
      }
      case TK::Float: {
        ExprP e = node(EK::Float, line);
        e->dval = take().dval;
        return e;
      }
      case TK::Str: {
        ExprP e = node(EK::Str, line);
        e->sval = take().s;
        return e;
      }
      case TK::Template: {
        Token tt = take();
        return template_expr(tt);
      }
      case TK::Op:
        if (t.s == "(") {
          take();
          ExprP e = expr();
          expect(")");
          return e;
        }
        if (t.s == "[") {
          take();
          return array_literal("]", line);
        }
        syntax("unexpected '" + t.s + "'", line);
      case TK::Ident: {
        std::string name = take().s;
        std::string w = lower(name);
        if (w == "array" && is_op("(")) {
          take();
          return array_literal(")", line);
        }
        if (w == "isset" || w == "empty") {
          expect("(");
          ExprP e = node(w == "isset" ? EK::Isset : EK::Empty, line);
          while (!is_op(")")) {
            e->kids.push_back(expr());
            if (!accept(",")) break;
          }
          expect(")");
          if (e->kids.empty() || (w == "empty" && e->kids.size() != 1)) syntax(w + "() takes " + (w == "empty" ? "one argument" : "arguments"), line);
          return e;
        }
        if (w == "exit" || w == "die") {
          ExprP e = node(EK::Exit, line);
          if (accept("(")) {
            if (!is_op(")")) e->kids.push_back(expr());
            expect(")");
          }
          return e;
        }
        if (w == "function" || w == "fn") refuse("closures", line);
        if (w == "new") refuse("objects (new)", line);
        if (w == "match") refuse("match", line);
        if (w == "list") refuse("list()", line);
        if (w == "static" || w == "self" || w == "parent") refuse("classes (" + w + ")", line);
        if (is_op("::")) refuse("classes (::)", line);
        if (is_op("(")) {
          take();
          ExprP e = node(EK::Call, line);
          e->sval = w;
          while (!is_op(")")) {
            if (is_op("...")) refuse("argument unpacking and first-class callables", peek().line);
            if (peek().k == TK::Ident && is_op(":", 1) && !is_op("::", 1)) refuse("named arguments", peek().line);
            e->kids.push_back(expr());
            if (!accept(",")) break;
          }
          expect(")");
          return e;
        }
        ExprP e = node(EK::Const, line);
        e->sval = (w == "true" || w == "false" || w == "null") ? w : name;
        return e;
      }
      case TK::Cast:
      case TK::Html:
      case TK::End: break;
    }
    syntax("unexpected '" + describe(t) + "'", line);
  }
};

}  // namespace

Program parse(const std::string &src) {
  Program prog;
  // A file is HTML until `<?php`; `<?=` and `<?` short tags are not taken.
  if (src.find("<?=") != std::string::npos) refuse("the <?= tag", 1);
  Lexer lx(src, false, 1);
  Parser p(lx.run(), &prog);
  p.program();
  return prog;
}

}  // namespace php
