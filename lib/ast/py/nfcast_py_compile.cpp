// nfcast-py: lexer, parser and the compiler to bytecode (docs/notes/nfcast-py.md, "Compiler").
//
// No C++ exceptions: the first error is recorded and the token position moves to the end, so every loop of the parser
// stops; the compiler checks the flag before it emits anything.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <map>
#include <memory>
#include <functional>
#include <set>

#include "nfcast_py_impl.hpp"

namespace nfcast {
namespace py {

namespace {

// ---- tokens -----------------------------------------------------------------------------------------------------------
enum TokT { TK_NAME, TK_INT, TK_FLOAT, TK_STR, TK_FSTR, TK_OP, TK_NEWLINE, TK_INDENT, TK_DEDENT, TK_END };

struct Tok {
  TokT t{};
  std::string s;  // name, operator, string contents (escapes done; an f-string's raw body)
  int line = 0;
  std::int64_t iv = 0;
  double fv = 0;
  bool raw = false;  // f-string: r prefix
  std::string big_digits;  // integer literal past int64: digits, in big_base (0 when it fits)
  int big_base = 0;
};

struct Err {
  bool failed = false;
  std::string msg;
  int line = 0;
  void set(int ln, const std::string& m) {
    if (failed) return;
    failed = true;
    msg = m;
    line = ln;
  }
};

bool is_id_start(unsigned char c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80; }
bool is_id(unsigned char c) { return is_id_start(c) || (c >= '0' && c <= '9'); }

struct Lexer {
  std::string_view src;
  std::size_t p = 0;
  int line = 1;
  int paren = 0;
  std::vector<int> indents{0};
  std::vector<Tok> toks;
  Err& E;
  Lexer(std::string_view s, Err& e) : src(s), E(e) {}

  void push(TokT t, std::string s = "") {
    Tok k;
    k.t = t;
    k.s = std::move(s);
    k.line = line;
    toks.push_back(std::move(k));
  }

  bool read_escape(std::string& out, bool bytes) {
    char c = src[p++];
    switch (c) {
      case '\n': line++; return true;
      case '\\': out += '\\'; return true;
      case '\'': out += '\''; return true;
      case '"': out += '"'; return true;
      case 'a': out += '\a'; return true;
      case 'b': out += '\b'; return true;
      case 'f': out += '\f'; return true;
      case 'n': out += '\n'; return true;
      case 'r': out += '\r'; return true;
      case 't': out += '\t'; return true;
      case 'v': out += '\v'; return true;
      case 'x':
      case 'u':
      case 'U': {
        int n = c == 'x' ? 2 : c == 'u' ? 4 : 8;
        if (bytes && c != 'x') {
          out += '\\';
          out += c;
          return true;
        }
        std::uint32_t v = 0;
        for (int k = 0; k < n; k++) {
          if (p >= src.size() || !isxdigit(static_cast<unsigned char>(src[p]))) {
            E.set(line, "truncated \\" + std::string(1, c) + " escape");
            return false;
          }
          char h = src[p++];
          v = v * 16 + (h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
        }
        if (c == 'x' && bytes)
          out += static_cast<char>(v);
        else
          utf8_put(out, v);
        return true;
      }
      default:
        if (c >= '0' && c <= '7') {
          std::uint32_t v = c - '0';
          for (int k = 0; k < 2 && p < src.size() && src[p] >= '0' && src[p] <= '7'; k++) v = v * 8 + (src[p++] - '0');
          utf8_put(out, v);
          return true;
        }
        out += '\\';
        out += c;
        return true;
    }
  }

  // A string literal at p (after its prefix).
  bool string(bool raw, bool fstr, bool bytes) {
    char q = src[p];
    bool triple = p + 2 < src.size() && src[p + 1] == q && src[p + 2] == q;
    p += triple ? 3 : 1;
    int start_line = line;
    std::string out;
    for (;;) {
      if (p >= src.size()) {
        E.set(start_line, "unterminated string literal");
        return false;
      }
      char c = src[p];
      if (c == q) {
        if (!triple) {
          p++;
          break;
        }
        if (p + 2 < src.size() + 0 && src[p + 1] == q && src[p + 2] == q) {
          p += 3;
          break;
        }
      }
      if (c == '\n') {
        if (!triple) {
          E.set(start_line, "unterminated string literal");
          return false;
        }
        line++;
      }
      if (c == '\\' && p + 1 < src.size()) {
        if (raw || fstr) {  // an f-string's escapes are done per literal part by the parser
          out += c;
          out += src[p + 1];
          if (src[p + 1] == '\n') line++;
          p += 2;
          continue;
        }
        p++;
        if (!read_escape(out, bytes)) return false;
        continue;
      }
      out += c;
      p++;
    }
    Tok k;
    k.t = fstr ? TK_FSTR : TK_STR;
    k.s = std::move(out);
    k.line = start_line;
    k.raw = raw;
    toks.push_back(std::move(k));
    return true;
  }

  bool number() {
    std::size_t b = p;
    std::string digits;
    auto take_digits = [&](auto ok) {
      while (p < src.size() && (ok(src[p]) || (src[p] == '_' && p + 1 < src.size() && ok(src[p + 1])))) {
        if (src[p] != '_') digits += src[p];
        p++;
      }
    };
    if (src[p] == '0' && p + 1 < src.size() && strchr("xXoObB", src[p + 1])) {
      char kind = src[p + 1] | 32;
      p += 2;
      if (p < src.size() && src[p] == '_') p++;
      int base = kind == 'x' ? 16 : kind == 'o' ? 8 : 2;
      take_digits([&](char c) {
        return base == 16 ? isxdigit(static_cast<unsigned char>(c)) != 0 : base == 8 ? (c >= '0' && c <= '7') : (c == '0' || c == '1');
      });
      std::int64_t v;
      Tok k;
      k.t = TK_INT;
      k.line = line;
      if (digits.empty()) {
        E.set(line, "invalid number literal");
        return false;
      }
      if (str_to_int(digits, base, v)) {
        k.iv = v;
      } else {
        k.big_digits = digits;
        k.big_base = base;
      }
      toks.push_back(k);
      return true;
    }
    auto dig = [](char c) { return c >= '0' && c <= '9'; };
    take_digits(dig);
    bool isf = false;
    if (p < src.size() && src[p] == '.') {
      isf = true;
      digits += '.';
      p++;
      take_digits(dig);
    }
    if (p < src.size() && (src[p] == 'e' || src[p] == 'E')) {
      std::size_t save = p;
      std::string ex = "e";
      p++;
      if (p < src.size() && (src[p] == '+' || src[p] == '-')) ex += src[p++];
      if (p < src.size() && dig(src[p])) {
        isf = true;
        std::string d2;
        std::swap(d2, digits);
        take_digits(dig);
        std::swap(d2, digits);
        digits += ex + d2;
      } else {
        p = save;
      }
    }
    if (p < src.size() && (src[p] == 'j' || src[p] == 'J')) {
      E.set(line, "complex numbers are not supported");
      return false;
    }
    if (p < src.size() && is_id(static_cast<unsigned char>(src[p]))) {
      E.set(line, "invalid decimal literal");
      return false;
    }
    Tok k;
    k.line = line;
    if (isf) {
      k.t = TK_FLOAT;
      str_to_float(digits, k.fv);
    } else {
      k.t = TK_INT;
      if (digits.size() > 1 && digits[0] == '0' && digits.find_first_not_of('0') != std::string::npos) {
        E.set(line, "leading zeros in decimal integer literals are not permitted");
        return false;
      }
      if (!str_to_int(digits, 10, k.iv)) {
        k.big_digits = digits;
        k.big_base = 10;
      }
    }
    (void)b;
    toks.push_back(k);
    return true;
  }

  bool run() {
    bool at_line_start = true;
    while (!E.failed) {
      if (at_line_start && paren == 0) {
        // indentation of a logical line; blank and comment-only lines do not count
        int col = 0;
        std::size_t q = p;
        while (q < src.size() && (src[q] == ' ' || src[q] == '\t' || src[q] == '\f')) {
          col = src[q] == '\t' ? (col / 8 + 1) * 8 : src[q] == ' ' ? col + 1 : 0;
          q++;
        }
        if (q >= src.size()) {
          p = q;
          break;
        }
        if (src[q] == '#' || src[q] == '\n' || src[q] == '\r' || (src[q] == '\\' && q + 1 < src.size() && src[q + 1] == '\n')) {
          while (q < src.size() && src[q] != '\n') q++;
          if (q < src.size()) {
            q++;
            line++;
          }
          p = q;
          continue;
        }
        p = q;
        at_line_start = false;
        if (col > indents.back()) {
          indents.push_back(col);
          push(TK_INDENT);
        } else {
          while (col < indents.back()) {
            indents.pop_back();
            push(TK_DEDENT);
          }
          if (col != indents.back()) {
            E.set(line, "unindent does not match any outer indentation level");
            return false;
          }
        }
      }
      if (p >= src.size()) break;
      char c = src[p];
      if (c == ' ' || c == '\t' || c == '\f' || c == '\r') {
        p++;
        continue;
      }
      if (c == '#') {
        while (p < src.size() && src[p] != '\n') p++;
        continue;
      }
      if (c == '\\' && p + 1 < src.size() && (src[p + 1] == '\n' || src[p + 1] == '\r')) {
        p += src[p + 1] == '\r' && p + 2 < src.size() && src[p + 2] == '\n' ? 3 : 2;
        line++;
        continue;
      }
      if (c == '\n') {
        p++;
        if (paren == 0) {
          push(TK_NEWLINE);
          at_line_start = true;
        }
        line++;
        continue;
      }
      if (is_id_start(static_cast<unsigned char>(c))) {
        std::size_t b = p;
        while (p < src.size() && is_id(static_cast<unsigned char>(src[p]))) p++;
        std::string_view w = src.substr(b, p - b);
        if (p < src.size() && (src[p] == '\'' || src[p] == '"') && w.size() <= 2) {
          bool raw = false, f = false, bytes = false, okp = true;
          for (char ch : w) {
            char l = ch | 32;
            if (l == 'r')
              raw = true;
            else if (l == 'f')
              f = true;
            else if (l == 'b')
              bytes = true;
            else if (l != 'u')
              okp = false;
          }
          if (okp) {
            if (bytes) {
              E.set(line, "bytes literals are not supported");
              return false;
            }
            if (!string(raw, f, bytes)) return false;
            continue;
          }
        }
        push(TK_NAME, std::string(w));
        continue;
      }
      if ((c >= '0' && c <= '9') || (c == '.' && p + 1 < src.size() && src[p + 1] >= '0' && src[p + 1] <= '9')) {
        if (!number()) return false;
        continue;
      }
      if (c == '\'' || c == '"') {
        if (!string(false, false, false)) return false;
        continue;
      }
      static const char* ops3[] = {"**=", "//=", ">>=", "<<=", "...", nullptr};
      static const char* ops2[] = {"->", "**", "//", "<<", ">>", "<=", ">=", "==", "!=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "@=", ":=", nullptr};
      std::string op;
      for (int k = 0; ops3[k]; k++)
        if (src.substr(p, 3) == ops3[k]) op = ops3[k];
      if (op.empty())
        for (int k = 0; ops2[k]; k++)
          if (src.substr(p, 2) == ops2[k]) op = ops2[k];
      if (op.empty()) {
        if (!strchr("+-*/%@&|^~<>()[]{},:.;=", c)) {
          E.set(line, std::string("invalid character '") + c + "'");
          return false;
        }
        op = std::string(1, c);
      }
      if (op == "(" || op == "[" || op == "{") paren++;
      if ((op == ")" || op == "]" || op == "}") && paren > 0) paren--;
      p += op.size();
      push(TK_OP, op);
    }
    if (E.failed) return false;
    if (!toks.empty() && toks.back().t != TK_NEWLINE && toks.back().t != TK_DEDENT && toks.back().t != TK_INDENT) push(TK_NEWLINE);
    while (indents.size() > 1) {
      indents.pop_back();
      push(TK_DEDENT);
    }
    push(TK_END);
    return true;
  }
};

// ---- AST ----------------------------------------------------------------------------------------------------------------
enum NK {
  // expressions
  N_NAME, N_CONST, N_FSTR, N_FVAL, N_BIN, N_UNARY, N_BOOL, N_CMP, N_IFEXP, N_LAMBDA, N_CALL, N_ATTR, N_SUB, N_SLICE,
  N_STAR, N_LIST, N_TUPLE, N_SET, N_DICT, N_LISTCOMP, N_SETCOMP, N_DICTCOMP, N_GENEXP, N_YIELD, N_YIELDFROM, N_NAMED,
  N_KW, N_COMPFOR,
  // statements
  S_EXPR, S_ASSIGN, S_AUG, S_ANN, S_IF, S_WHILE, S_FOR, S_BREAK, S_CONTINUE, S_PASS, S_DEF, S_CLASS, S_RETURN, S_GLOBAL,
  S_NONLOCAL, S_TRY, S_HANDLER, S_RAISE, S_WITH, S_WITHITEM, S_DEL, S_ASSERT, S_IMPORT, S_FROM
};
enum CT { C_NONE, C_TRUE, C_FALSE, C_INT, C_FLOAT, C_STR, C_ELLIPSIS, C_BIGINT };

struct Args;
struct Node {
  NK k;
  int line;
  int op = 0;  // operator; N_CONST: CT; N_FVAL: conversion
  std::string s;
  std::int64_t iv = 0;
  double fv = 0;
  std::vector<Node*> a;  // children (meaning per kind)
  std::vector<Node*> body, orelse, fin;
  std::vector<int> ops;
  std::vector<std::string> names, asnames;
  Args* args = nullptr;
};

struct Args {
  std::vector<std::string> pos;
  std::vector<Node*> defaults;  // for the last defaults.size() of pos
  std::string vararg, kwarg;
  std::vector<std::string> kwonly;
  std::vector<Node*> kwdefaults;  // per kwonly, null when required
};

// ---- parser -------------------------------------------------------------------------------------------------------------
struct Parser {
  std::vector<Tok>& T;
  std::size_t i = 0;
  Err& E;
  std::vector<std::unique_ptr<Node>> pool;
  std::vector<std::unique_ptr<Args>> apool;
  Parser(std::vector<Tok>& t, Err& e) : T(t), E(e) {}

  Node* mk(NK k, int line) {
    pool.emplace_back(new Node());
    Node* n = pool.back().get();
    n->k = k;
    n->line = line;
    return n;
  }
  Args* mkargs() {
    apool.emplace_back(new Args());
    return apool.back().get();
  }
  const Tok& cur() const { return T[i]; }
  int line() const { return T[i].line; }
  bool at_op(const char* o) const { return T[i].t == TK_OP && T[i].s == o; }
  bool at_kw(const char* w) const { return T[i].t == TK_NAME && T[i].s == w; }
  bool accept_op(const char* o) {
    if (!at_op(o)) return false;
    i++;
    return true;
  }
  bool accept_kw(const char* w) {
    if (!at_kw(w)) return false;
    i++;
    return true;
  }
  void fail(const std::string& m) {
    E.set(line(), m);
    i = T.size() - 1;  // the end token: every loop stops
  }
  void expect_op(const char* o) {
    if (!accept_op(o)) fail(std::string("invalid syntax: expected '") + o + "'");
  }
  static bool is_keyword(const std::string& s) {
    static const std::set<std::string> kws = {"False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del",
                                              "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is", "lambda",
                                              "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield"};
    return kws.count(s) != 0;
  }
  std::string name() {
    if (cur().t != TK_NAME || is_keyword(cur().s)) {
      fail("invalid syntax: expected a name");
      return "";
    }
    return T[i++].s;
  }

  // ---- statements ----
  std::vector<Node*> file() {
    std::vector<Node*> out;
    while (cur().t != TK_END) {
      if (cur().t == TK_NEWLINE) {
        i++;
        continue;
      }
      if (cur().t == TK_INDENT) {
        fail("unexpected indent");
        break;
      }
      statement(out);
    }
    return out;
  }

  std::vector<Node*> block() {
    std::vector<Node*> out;
    expect_op(":");
    if (cur().t == TK_NEWLINE) {
      i++;
      if (cur().t != TK_INDENT) {
        fail("expected an indented block");
        return out;
      }
      i++;
      while (cur().t != TK_DEDENT && cur().t != TK_END) {
        if (cur().t == TK_NEWLINE) {
          i++;
          continue;
        }
        statement(out);
      }
      if (cur().t == TK_DEDENT) i++;
    } else {
      simple(out);
    }
    return out;
  }

  void statement(std::vector<Node*>& out) {
    int ln = line();
    if (at_kw("if")) {
      i++;
      out.push_back(if_rest(ln));
    } else if (at_kw("while")) {
      i++;
      Node* n = mk(S_WHILE, ln);
      n->a.push_back(named_test());
      n->body = block();
      if (accept_kw("else")) n->orelse = block();
      out.push_back(n);
    } else if (at_kw("for")) {
      i++;
      Node* n = mk(S_FOR, ln);
      n->a.push_back(target_list());
      if (!accept_kw("in")) fail("invalid syntax: expected 'in'");
      n->a.push_back(testlist());
      n->body = block();
      if (accept_kw("else")) n->orelse = block();
      out.push_back(n);
    } else if (at_kw("try")) {
      i++;
      Node* n = mk(S_TRY, ln);
      n->body = block();
      while (at_kw("except")) {
        Node* h = mk(S_HANDLER, line());
        i++;
        if (!at_op(":")) {
          h->a.push_back(test());
          if (accept_op(",")) {
            Node* t = mk(N_TUPLE, h->line);
            t->a.push_back(h->a[0]);
            do t->a.push_back(test());
            while (accept_op(","));
            h->a[0] = t;
          }
          if (accept_kw("as")) h->s = name();
        }
        h->body = block();
        n->a.push_back(h);
      }
      if (accept_kw("else")) n->orelse = block();
      if (accept_kw("finally")) n->fin = block();
      if (n->a.empty() && n->fin.empty()) fail("expected 'except' or 'finally' block");
      out.push_back(n);
    } else if (at_kw("with")) {
      i++;
      Node* n = mk(S_WITH, ln);
      do {
        Node* it = mk(S_WITHITEM, line());
        it->a.push_back(test());
        it->a.push_back(accept_kw("as") ? target() : nullptr);
        n->a.push_back(it);
      } while (accept_op(","));
      n->body = block();
      out.push_back(n);
    } else if (at_kw("def")) {
      i++;
      out.push_back(funcdef(ln, {}));
    } else if (at_kw("class")) {
      i++;
      out.push_back(classdef(ln, {}));
    } else if (at_op("@")) {
      std::vector<Node*> decos;
      while (accept_op("@")) {
        decos.push_back(named_test());
        if (cur().t != TK_NEWLINE) fail("invalid syntax");
        i++;
      }
      int l2 = line();
      if (accept_kw("def"))
        out.push_back(funcdef(l2, decos));
      else if (accept_kw("class"))
        out.push_back(classdef(l2, decos));
      else
        fail("invalid syntax: a decorator must precede def or class");
    } else if (at_kw("async")) {
      fail("async is not supported");
    } else {
      simple(out);
    }
  }

  Node* if_rest(int ln) {
    Node* n = mk(S_IF, ln);
    n->a.push_back(named_test());
    n->body = block();
    if (at_kw("elif")) {
      int l2 = line();
      i++;
      n->orelse.push_back(if_rest(l2));
    } else if (accept_kw("else")) {
      n->orelse = block();
    }
    return n;
  }

  Node* funcdef(int ln, std::vector<Node*> decos) {
    Node* n = mk(S_DEF, ln);
    n->s = name();
    expect_op("(");
    n->args = arglist_def(")");
    expect_op(")");
    if (accept_op("->")) test();
    n->a = std::move(decos);
    n->body = block();
    return n;
  }

  Node* classdef(int ln, std::vector<Node*> decos) {
    Node* n = mk(S_CLASS, ln);
    n->s = name();
    std::vector<Node*> bases;
    if (accept_op("(")) {
      while (!at_op(")") && cur().t != TK_END) {
        if (cur().t == TK_NAME && T[i + 1].t == TK_OP && T[i + 1].s == "=") {
          fail("class keywords (metaclass=...) are not supported");
          break;
        }
        bases.push_back(test());
        if (!accept_op(",")) break;
      }
      expect_op(")");
    }
    n->a = std::move(decos);
    n->orelse = std::move(bases);  // the bases
    n->body = block();
    return n;
  }

  // def / lambda parameters, up to END (")" or ":").
  Args* arglist_def(const char* end) {
    Args* A = mkargs();
    bool kwonly = false;
    std::set<std::string> seen;
    auto check = [&](const std::string& s) {
      if (!seen.insert(s).second) fail("duplicate argument '" + s + "' in function definition");
    };
    while (!at_op(end) && cur().t != TK_END) {
      if (accept_op("**")) {
        A->kwarg = name();
        check(A->kwarg);
        if (std::string(end) == ")" && accept_op(":")) test();
        accept_op(",");
        break;
      }
      if (accept_op("*")) {
        kwonly = true;
        if (!at_op(",") && !at_op(end)) {
          A->vararg = name();
          check(A->vararg);
          if (std::string(end) == ")" && accept_op(":")) test();
        }
      } else if (accept_op("/")) {
        // positional-only marker: the parameters before it stay positional-or-keyword here
      } else {
        std::string nm = name();
        check(nm);
        if (std::string(end) == ")" && accept_op(":")) test();
        Node* def = nullptr;
        if (accept_op("=")) def = test();
        if (kwonly) {
          A->kwonly.push_back(nm);
          A->kwdefaults.push_back(def);
        } else {
          if (!def && !A->defaults.empty()) fail("parameter without a default follows parameter with a default");
          A->pos.push_back(nm);
          if (def) A->defaults.push_back(def);
        }
      }
      if (!accept_op(",")) break;
    }
    return A;
  }

  void simple(std::vector<Node*>& out) {
    for (;;) {
      out.push_back(small());
      if (!accept_op(";")) break;
      if (cur().t == TK_NEWLINE) break;
    }
    if (cur().t != TK_NEWLINE && cur().t != TK_END) {
      fail("invalid syntax");
      return;
    }
    if (cur().t == TK_NEWLINE) i++;
  }

  Node* small() {
    int ln = line();
    if (accept_kw("pass")) return mk(S_PASS, ln);
    if (accept_kw("break")) return mk(S_BREAK, ln);
    if (accept_kw("continue")) return mk(S_CONTINUE, ln);
    if (accept_kw("return")) {
      Node* n = mk(S_RETURN, ln);
      if (!at_end_of_simple()) n->a.push_back(testlist_star());
      return n;
    }
    if (accept_kw("raise")) {
      Node* n = mk(S_RAISE, ln);
      if (!at_end_of_simple()) {
        n->a.push_back(test());
        if (accept_kw("from")) n->a.push_back(test());
      }
      return n;
    }
    if (at_kw("global") || at_kw("nonlocal")) {
      Node* n = mk(at_kw("global") ? S_GLOBAL : S_NONLOCAL, ln);
      i++;
      do n->names.push_back(name());
      while (accept_op(","));
      return n;
    }
    if (accept_kw("del")) {
      Node* n = mk(S_DEL, ln);
      do {
        if (at_end_of_simple()) break;
        n->a.push_back(target());
      } while (accept_op(","));
      return n;
    }
    if (accept_kw("assert")) {
      Node* n = mk(S_ASSERT, ln);
      n->a.push_back(test());
      if (accept_op(",")) n->a.push_back(test());
      return n;
    }
    if (accept_kw("import")) {
      Node* n = mk(S_IMPORT, ln);
      do {
        std::string m = dotted();
        n->names.push_back(m);
        n->asnames.push_back(accept_kw("as") ? name() : "");
      } while (accept_op(","));
      return n;
    }
    if (accept_kw("from")) {
      Node* n = mk(S_FROM, ln);
      while (at_op(".") || at_op("...")) {
        fail("relative imports are not supported");
        return n;
      }
      n->s = dotted();
      if (!accept_kw("import")) fail("invalid syntax: expected 'import'");
      if (accept_op("*")) {
        n->names.push_back("*");
        n->asnames.push_back("");
        return n;
      }
      bool par = accept_op("(");
      do {
        if (par && at_op(")")) break;
        n->names.push_back(name());
        n->asnames.push_back(accept_kw("as") ? name() : "");
      } while (accept_op(","));
      if (par) expect_op(")");
      return n;
    }
    // expression statement, assignment
    Node* first = at_kw("yield") ? yield_expr() : testlist_star();
    static const char* augs[] = {"+=", "-=", "*=", "/=", "//=", "%=", "**=", "<<=", ">>=", "&=", "|=", "^=", "@="};
    static const int augop[] = {B_ADD, B_SUB, B_MUL, B_TRUEDIV, B_FLOORDIV, B_MOD, B_POW, B_LSHIFT, B_RSHIFT, B_AND, B_OR, B_XOR, B_MATMUL};
    for (int k = 0; k < 13; k++) {
      if (accept_op(augs[k])) {
        Node* n = mk(S_AUG, ln);
        n->op = augop[k];
        if (first->k != N_NAME && first->k != N_ATTR && first->k != N_SUB) fail("'" + std::string("expression") + "' is an illegal expression for augmented assignment");
        n->a.push_back(first);
        n->a.push_back(at_kw("yield") ? yield_expr() : testlist());
        return n;
      }
    }
    if (at_op(":") ) {
      i++;
      Node* n = mk(S_ANN, ln);
      n->a.push_back(first);
      test();  // the annotation is not evaluated
      n->a.push_back(accept_op("=") ? (at_kw("yield") ? yield_expr() : testlist_star()) : nullptr);
      return n;
    }
    if (at_op("=")) {
      Node* n = mk(S_ASSIGN, ln);
      n->a.push_back(first);
      while (accept_op("=")) n->a.push_back(at_kw("yield") ? yield_expr() : testlist_star());
      for (std::size_t k = 0; k + 1 < n->a.size(); k++) check_target(n->a[k]);
      return n;
    }
    Node* n = mk(S_EXPR, ln);
    n->a.push_back(first);
    return n;
  }

  void check_target(Node* t) {
    switch (t->k) {
      case N_NAME:
      case N_ATTR:
      case N_SUB:
        return;
      case N_STAR:
        check_target(t->a[0]);
        return;
      case N_TUPLE:
      case N_LIST:
        for (Node* x : t->a) check_target(x);
        return;
      default:
        E.set(t->line, "cannot assign to expression");
        i = T.size() - 1;
    }
  }

  bool at_end_of_simple() const { return cur().t == TK_NEWLINE || cur().t == TK_END || at_op(";"); }

  std::string dotted() {
    std::string s = name();
    while (accept_op(".")) s += "." + name();
    return s;
  }

  // ---- expressions ----
  Node* yield_expr() {
    int ln = line();
    i++;  // yield
    if (accept_kw("from")) {
      Node* n = mk(N_YIELDFROM, ln);
      n->a.push_back(test());
      return n;
    }
    Node* n = mk(N_YIELD, ln);
    if (!at_end_of_simple() && !at_op(")") && !at_op("=") && !at_op("]") && !at_op("}")) n->a.push_back(testlist_star());
    return n;
  }

  // a, b, *c  (tuple when a comma appears)
  Node* testlist_star() {
    int ln = line();
    Node* first = star_or_test();
    if (!at_op(",")) return first;
    Node* t = mk(N_TUPLE, ln);
    t->a.push_back(first);
    while (accept_op(",")) {
      if (at_end_of_simple() || at_op("=") || at_op(")") || at_op(":") || is_aug()) break;
      t->a.push_back(star_or_test());
    }
    return t;
  }
  bool is_aug() const {
    if (cur().t != TK_OP) return false;
    const std::string& s = cur().s;
    return s.size() >= 2 && s.back() == '=' && s != "==" && s != "<=" && s != ">=" && s != "!=";
  }
  Node* testlist() { return testlist_star(); }
  Node* star_or_test() {
    if (at_op("*")) {
      int ln = line();
      i++;
      Node* n = mk(N_STAR, ln);
      n->a.push_back(expr());
      return n;
    }
    return named_test();
  }
  Node* named_test() {
    if (cur().t == TK_NAME && T[i + 1].t == TK_OP && T[i + 1].s == ":=") {
      Node* n = mk(N_NAMED, line());
      Node* nm = mk(N_NAME, line());
      nm->s = name();
      i++;
      n->a.push_back(nm);
      n->a.push_back(test());
      return n;
    }
    return test();
  }

  // for-loop / comprehension targets: a, b  (no 'in' parsing)
  Node* target_list() {
    int ln = line();
    Node* first = target();
    if (!at_op(",")) return first;
    Node* t = mk(N_TUPLE, ln);
    t->a.push_back(first);
    while (accept_op(",")) {
      if (at_kw("in") || at_op("=")) break;
      t->a.push_back(target());
    }
    return t;
  }
  Node* target() {
    Node* t;
    if (at_op("*")) {
      int ln = line();
      i++;
      t = mk(N_STAR, ln);
      t->a.push_back(bor());
    } else {
      t = bor();
    }
    check_target(t);
    return t;
  }

  Node* test() {
    if (at_kw("lambda")) return lambda(true);
    int ln = line();
    Node* c = or_test();
    if (at_kw("if")) {
      i++;
      Node* n = mk(N_IFEXP, ln);
      Node* cond = or_test();
      if (!accept_kw("else")) fail("expected 'else' after 'if' expression");
      n->a.push_back(cond);
      n->a.push_back(c);
      n->a.push_back(test());
      return n;
    }
    return c;
  }
  Node* test_nocond() {
    if (at_kw("lambda")) return lambda(false);
    return or_test();
  }
  Node* lambda(bool cond) {
    int ln = line();
    i++;
    Node* n = mk(N_LAMBDA, ln);
    n->args = arglist_def(":");
    expect_op(":");
    n->a.push_back(cond ? test() : test_nocond());
    return n;
  }
  Node* or_test() {
    int ln = line();
    Node* l = and_test();
    if (!at_kw("or")) return l;
    Node* n = mk(N_BOOL, ln);
    n->op = 1;
    n->a.push_back(l);
    while (accept_kw("or")) n->a.push_back(and_test());
    return n;
  }
  Node* and_test() {
    int ln = line();
    Node* l = not_test();
    if (!at_kw("and")) return l;
    Node* n = mk(N_BOOL, ln);
    n->op = 0;
    n->a.push_back(l);
    while (accept_kw("and")) n->a.push_back(not_test());
    return n;
  }
  Node* not_test() {
    if (at_kw("not")) {
      int ln = line();
      i++;
      Node* n = mk(N_UNARY, ln);
      n->op = UNARY_NOT;
      n->a.push_back(not_test());
      return n;
    }
    return comparison();
  }
  Node* comparison() {
    int ln = line();
    Node* l = bor();
    Node* n = nullptr;
    for (;;) {
      int op = -1;
      if (at_op("<"))
        op = C_LT;
      else if (at_op("<="))
        op = C_LE;
      else if (at_op("=="))
        op = C_EQ;
      else if (at_op("!="))
        op = C_NE;
      else if (at_op(">"))
        op = C_GT;
      else if (at_op(">="))
        op = C_GE;
      else if (at_kw("in"))
        op = C_IN;
      else if (at_kw("not") && T[i + 1].t == TK_NAME && T[i + 1].s == "in") {
        op = C_NOTIN;
        i++;
      } else if (at_kw("is")) {
        op = C_IS;
        if (T[i + 1].t == TK_NAME && T[i + 1].s == "not") {
          op = C_ISNOT;
          i++;
        }
      }
      if (op < 0) break;
      i++;
      if (!n) {
        n = mk(N_CMP, ln);
        n->a.push_back(l);
      }
      n->ops.push_back(op);
      n->a.push_back(bor());
    }
    return n ? n : l;
  }
  Node* binary(Node* (Parser::*sub)(), std::initializer_list<std::pair<const char*, int>> ops) {
    int ln = line();
    Node* l = (this->*sub)();
    for (;;) {
      int op = -1;
      for (auto& o : ops)
        if (at_op(o.first)) op = o.second;
      if (op < 0) return l;
      i++;
      Node* n = mk(N_BIN, ln);
      n->op = op;
      n->a.push_back(l);
      n->a.push_back((this->*sub)());
      l = n;
    }
  }
  Node* expr() { return bor(); }
  Node* bor() { return binary(&Parser::bxor, {{"|", B_OR}}); }
  Node* bxor() { return binary(&Parser::band, {{"^", B_XOR}}); }
  Node* band() { return binary(&Parser::shift, {{"&", B_AND}}); }
  Node* shift() { return binary(&Parser::arith, {{"<<", B_LSHIFT}, {">>", B_RSHIFT}}); }
  Node* arith() { return binary(&Parser::term, {{"+", B_ADD}, {"-", B_SUB}}); }
  Node* term() { return binary(&Parser::factor, {{"*", B_MUL}, {"/", B_TRUEDIV}, {"//", B_FLOORDIV}, {"%", B_MOD}, {"@", B_MATMUL}}); }
  Node* factor() {
    int ln = line();
    int op = at_op("-") ? UNARY_NEG : at_op("+") ? UNARY_POS : at_op("~") ? UNARY_INVERT : -1;
    if (op >= 0) {
      i++;
      Node* x = factor();
      if (op == UNARY_NEG && x->k == N_CONST && (x->op == C_INT || x->op == C_FLOAT) && !x->s.size()) {
        // fold so that -9223372036854775808 and the constant tables stay plain
        if (x->op == C_INT)
          x->iv = static_cast<std::int64_t>(0ull - static_cast<std::uint64_t>(x->iv));
        else
          x->fv = -x->fv;
        x->s = "neg";
        return x;
      }
      Node* n = mk(N_UNARY, ln);
      n->op = op;
      n->a.push_back(x);
      return n;
    }
    return power();
  }
  Node* power() {
    int ln = line();
    if (at_kw("await")) fail("await is not supported");
    Node* b = atom_expr();
    if (accept_op("**")) {
      Node* n = mk(N_BIN, ln);
      n->op = B_POW;
      n->a.push_back(b);
      n->a.push_back(factor());
      return n;
    }
    return b;
  }
  Node* atom_expr() {
    Node* x = atom();
    for (;;) {
      int ln = line();
      if (accept_op("(")) {
        Node* c = mk(N_CALL, ln);
        c->a.push_back(x);
        call_args(c);
        expect_op(")");
        x = c;
      } else if (accept_op("[")) {
        Node* s = mk(N_SUB, ln);
        s->a.push_back(x);
        s->a.push_back(subscripts());
        expect_op("]");
        x = s;
      } else if (accept_op(".")) {
        Node* a = mk(N_ATTR, ln);
        a->a.push_back(x);
        a->s = name();
        x = a;
      } else {
        return x;
      }
    }
  }
  void call_args(Node* c) {
    // c->a[0] the function; positional args (N_STAR for *) then N_KW (s empty for **)
    bool seen_kw = false;
    while (!at_op(")") && cur().t != TK_END) {
      int ln = line();
      if (accept_op("**")) {
        Node* k = mk(N_KW, ln);
        k->a.push_back(test());
        c->a.push_back(k);
        seen_kw = true;
      } else if (accept_op("*")) {
        Node* s = mk(N_STAR, ln);
        s->a.push_back(test());
        c->a.push_back(s);
      } else if (cur().t == TK_NAME && T[i + 1].t == TK_OP && T[i + 1].s == "=") {
        Node* k = mk(N_KW, ln);
        k->s = name();
        i++;
        k->a.push_back(test());
        c->a.push_back(k);
        seen_kw = true;
      } else {
        Node* v = named_test();
        if (at_kw("for")) v = comprehension(N_GENEXP, v, nullptr, ln);
        if (seen_kw && v->k != N_STAR) {
          fail("positional argument follows keyword argument");
          return;
        }
        c->a.push_back(v);
      }
      if (!accept_op(",")) break;
    }
  }
  Node* subscripts() {
    int ln = line();
    Node* first = subscript();
    if (!at_op(",")) return first;
    Node* t = mk(N_TUPLE, ln);
    t->a.push_back(first);
    while (accept_op(",")) {
      if (at_op("]")) break;
      t->a.push_back(subscript());
    }
    return t;
  }
  Node* subscript() {
    int ln = line();
    Node* lo = nullptr;
    if (!at_op(":")) {
      lo = star_or_test();
      if (!at_op(":")) return lo;
    }
    Node* s = mk(N_SLICE, ln);
    i++;  // :
    Node* hi = (at_op(":") || at_op("]") || at_op(",")) ? nullptr : test();
    Node* st = nullptr;
    if (accept_op(":") && !at_op("]") && !at_op(",")) st = test();
    s->a = {lo, hi, st};
    return s;
  }
  Node* comprehension(NK kind, Node* elt, Node* val, int ln) {
    Node* n = mk(kind, ln);
    n->a.push_back(elt);
    n->a.push_back(val);
    while (at_kw("for")) {
      Node* f = mk(N_COMPFOR, line());
      i++;
      f->a.push_back(target_list());
      if (!accept_kw("in")) fail("invalid syntax: expected 'in'");
      f->a.push_back(or_test());
      while (at_kw("if")) {
        i++;
        f->a.push_back(test_nocond());
      }
      n->body.push_back(f);
    }
    return n;
  }
  Node* atom() {
    const Tok& t = cur();
    int ln = t.line;
    if (t.t == TK_NAME) {
      if (t.s == "None" || t.s == "True" || t.s == "False") {
        Node* c = mk(N_CONST, ln);
        c->op = t.s == "None" ? C_NONE : t.s == "True" ? C_TRUE : C_FALSE;
        i++;
        return c;
      }
      if (t.s == "yield") {
        fail("'yield' outside parentheses here is not supported");
        return mk(N_CONST, ln);
      }
      Node* n = mk(N_NAME, ln);
      n->s = name();
      return n;
    }
    if (t.t == TK_INT || t.t == TK_FLOAT) {
      Node* c = mk(N_CONST, ln);
      if (!t.big_digits.empty()) {
        c->op = C_BIGINT;
        c->s = t.big_digits;
        c->iv = t.big_base;
      } else {
        c->op = t.t == TK_INT ? C_INT : C_FLOAT;
        c->iv = t.iv;
        c->fv = t.fv;
      }
      i++;
      return c;
    }
    if (t.t == TK_STR || t.t == TK_FSTR) return strings();
    if (accept_op("...")) {
      Node* c = mk(N_CONST, ln);
      c->op = C_ELLIPSIS;
      return c;
    }
    if (accept_op("(")) {
      if (accept_op(")")) return mk(N_TUPLE, ln);
      if (at_kw("yield")) {
        Node* y = yield_expr();
        expect_op(")");
        return y;
      }
      Node* first = star_or_test();
      if (at_kw("for")) {
        Node* g = comprehension(N_GENEXP, first, nullptr, ln);
        expect_op(")");
        return g;
      }
      if (!at_op(",")) {
        expect_op(")");
        return first;
      }
      Node* tup = mk(N_TUPLE, ln);
      tup->a.push_back(first);
      while (accept_op(",")) {
        if (at_op(")")) break;
        tup->a.push_back(star_or_test());
      }
      expect_op(")");
      return tup;
    }
    if (accept_op("[")) {
      Node* l = mk(N_LIST, ln);
      if (accept_op("]")) return l;
      Node* first = star_or_test();
      if (at_kw("for")) {
        Node* c = comprehension(N_LISTCOMP, first, nullptr, ln);
        expect_op("]");
        return c;
      }
      l->a.push_back(first);
      while (accept_op(",")) {
        if (at_op("]")) break;
        l->a.push_back(star_or_test());
      }
      expect_op("]");
      return l;
    }
    if (accept_op("{")) {
      if (accept_op("}")) return mk(N_DICT, ln);
      if (accept_op("**")) {
        Node* d = mk(N_DICT, ln);
        d->a.push_back(nullptr);
        d->a.push_back(bor());
        dict_rest(d);
        return d;
      }
      Node* first = star_or_test();
      if (accept_op(":")) {
        Node* v = test();
        if (at_kw("for")) {
          Node* c = comprehension(N_DICTCOMP, first, v, ln);
          expect_op("}");
          return c;
        }
        Node* d = mk(N_DICT, ln);
        d->a.push_back(first);
        d->a.push_back(v);
        dict_rest(d);
        return d;
      }
      if (at_kw("for")) {
        Node* c = comprehension(N_SETCOMP, first, nullptr, ln);
        expect_op("}");
        return c;
      }
      Node* s = mk(N_SET, ln);
      s->a.push_back(first);
      while (accept_op(",")) {
        if (at_op("}")) break;
        s->a.push_back(star_or_test());
      }
      expect_op("}");
      return s;
    }
    fail("invalid syntax");
    return mk(N_CONST, ln);
  }
  void dict_rest(Node* d) {
    while (accept_op(",")) {
      if (at_op("}")) break;
      if (accept_op("**")) {
        d->a.push_back(nullptr);
        d->a.push_back(bor());
        continue;
      }
      d->a.push_back(test());
      expect_op(":");
      d->a.push_back(test());
    }
    expect_op("}");
  }

  // Adjacent literals concatenate; any f-string makes the whole an N_FSTR of parts (N_CONST str, N_FVAL).
  Node* strings() {
    int ln = line();
    std::vector<Node*> parts;
    bool any_f = false;
    std::string acc;
    auto flush = [&]() {
      if (acc.empty()) return;
      Node* c = mk(N_CONST, ln);
      c->op = C_STR;
      c->s = acc;
      parts.push_back(c);
      acc.clear();
    };
    while (cur().t == TK_STR || cur().t == TK_FSTR) {
      const Tok& t = cur();
      i++;
      if (t.t == TK_STR) {
        acc += t.s;
        continue;
      }
      any_f = true;
      if (!fstring(t, parts, acc, flush)) return mk(N_CONST, ln);
    }
    if (!any_f) {
      Node* c = mk(N_CONST, ln);
      c->op = C_STR;
      c->s = acc;
      return c;
    }
    flush();
    Node* f = mk(N_FSTR, ln);
    f->a = parts;
    return f;
  }

  std::string unescape(std::string_view s, bool raw, int ln) {
    if (raw) return std::string(s);
    std::string out;
    Err e2;
    Lexer L(s, e2);
    L.line = ln;
    while (L.p < s.size()) {
      if (s[L.p] == '\\' && L.p + 1 < s.size()) {
        L.p++;
        L.read_escape(out, false);
      } else {
        out += s[L.p++];
      }
    }
    if (e2.failed) E.set(ln, e2.msg);
    return out;
  }

  // An f-string body: literal text, {{ }}, and {expr[=][!c][:spec]}.
  bool fstring(const Tok& t, std::vector<Node*>& parts, std::string& acc, const std::function<void()>& flush) {
    const std::string& s = t.s;
    std::size_t p = 0;
    std::string lit;
    while (p < s.size()) {
      char c = s[p];
      if (c == '{' && p + 1 < s.size() && s[p + 1] == '{') {
        lit += '{';
        p += 2;
        continue;
      }
      if (c == '}' && p + 1 < s.size() && s[p + 1] == '}') {
        lit += '}';
        p += 2;
        continue;
      }
      if (c == '}') {
        fail("f-string: single '}' is not allowed");
        return false;
      }
      if (c != '{') {
        lit += c;
        p++;
        continue;
      }
      acc += unescape(lit, t.raw, t.line);
      lit.clear();
      // the expression: up to a top-level ! : = or }
      std::size_t b = ++p;
      int depth = 0;
      char inq = 0;
      while (p < s.size()) {
        char d = s[p];
        if (inq) {
          if (d == inq) inq = 0;
        } else if (d == '\'' || d == '"') {
          inq = d;
        } else if (d == '(' || d == '[' || d == '{') {
          depth++;
        } else if (d == ')' || d == ']' || d == '}') {
          if (depth == 0) break;
          depth--;
        } else if (depth == 0 && (d == ':' || (d == '!' && p + 1 < s.size() && s[p + 1] != '=') ||
                                  (d == '=' && p + 1 < s.size() && s[p + 1] != '=' && p > b && !strchr("=!<>", s[p - 1])))) {
          break;
        }
        p++;
      }
      std::string ex = s.substr(b, p - b);
      bool debug = false;
      if (p < s.size() && s[p] == '=') {
        debug = true;
        p++;
      }
      int conv = 0;
      if (p < s.size() && s[p] == '!') {
        if (p + 1 >= s.size() || !strchr("sra", s[p + 1])) {
          fail("f-string: invalid conversion character");
          return false;
        }
        conv = s[p + 1];
        p += 2;
      }
      Node* spec = nullptr;
      if (p < s.size() && s[p] == ':') {
        std::size_t sb = ++p;
        int d2 = 0;
        while (p < s.size() && !(s[p] == '}' && d2 == 0)) {
          if (s[p] == '{') d2++;
          if (s[p] == '}') d2--;
          p++;
        }
        Tok st = t;
        st.s = s.substr(sb, p - sb);
        std::vector<Node*> sparts;
        std::string sacc;
        auto sflush = [&]() {
          if (sacc.empty()) return;
          Node* c = mk(N_CONST, t.line);
          c->op = C_STR;
          c->s = sacc;
          sparts.push_back(c);
          sacc.clear();
        };
        if (!fstring(st, sparts, sacc, sflush)) return false;
        sflush();
        spec = mk(N_FSTR, t.line);
        spec->a = sparts;
      }
      if (p >= s.size() || s[p] != '}') {
        fail("f-string: expecting '}'");
        return false;
      }
      p++;
      // parse the expression with a lexer of its own
      Err e2;
      std::string wrapped = "(" + ex + ")";
      Lexer L(wrapped, e2);
      L.line = t.line;
      if (!L.run()) {
        E.set(t.line, "f-string: " + e2.msg);
        i = T.size() - 1;
        return false;
      }
      Parser P2(L.toks, e2);
      Node* x = P2.testlist_star();
      if (e2.failed || P2.cur().t != TK_NEWLINE) {
        E.set(t.line, "f-string: invalid expression");
        i = T.size() - 1;
        return false;
      }
      for (auto& u : P2.pool) pool.push_back(std::move(u));
      for (auto& u : P2.apool) apool.push_back(std::move(u));
      if (debug) {
        acc += ex + "=";
        if (!conv && !spec) conv = 'r';
      }
      flush();
      Node* fv = mk(N_FVAL, t.line);
      fv->op = conv;
      fv->a.push_back(x);
      fv->a.push_back(spec);
      parts.push_back(fv);
    }
    acc += unescape(lit, t.raw, t.line);
    return true;
  }
};

// ---- scopes -------------------------------------------------------------------------------------------------------------
enum ScopeKind { SC_MODULE, SC_FUNCTION, SC_CLASS };
enum SymFlag { F_LOCAL = 1, F_PARAM = 2, F_GLOBAL = 4, F_NONLOCAL = 8, F_USE = 16 };
enum Resolved { R_LOCAL, R_CELL, R_FREE, R_GLOBAL_EXPLICIT, R_GLOBAL_IMPLICIT, R_NAME };

struct Scope {
  ScopeKind kind;
  Node* node;
  Scope* parent;
  std::string name;
  std::map<std::string, int> flags;
  std::vector<std::string> order;  // first appearance
  std::vector<std::unique_ptr<Scope>> kids;
  std::map<std::string, Resolved> res;
  std::vector<std::string> params;
  bool generator = false;
  bool comprehension = false;
  bool needs_class_cell = false;
  std::vector<std::string> cellvars, freevars;
  void add(const std::string& n, int f) {
    if (!flags.count(n)) order.push_back(n);
    flags[n] |= f;
  }
};

struct ScopeBuilder {
  Err& E;
  std::map<Node*, Scope*> of;  // def / lambda / class / comprehension node -> its scope
  explicit ScopeBuilder(Err& e) : E(e) {}

  Scope* child(Scope* parent, ScopeKind k, Node* n, const std::string& nm) {
    parent->kids.emplace_back(new Scope());
    Scope* s = parent->kids.back().get();
    s->kind = k;
    s->node = n;
    s->parent = parent;
    s->name = nm;
    of[n] = s;
    return s;
  }

  void params(Scope* s, Args* A) {
    for (auto& p : A->pos) {
      s->add(p, F_PARAM | F_LOCAL);
      s->params.push_back(p);
    }
    for (auto& p : A->kwonly) {
      s->add(p, F_PARAM | F_LOCAL);
      s->params.push_back(p);
    }
    if (!A->vararg.empty()) {
      s->add(A->vararg, F_PARAM | F_LOCAL);
      s->params.push_back(A->vararg);
    }
    if (!A->kwarg.empty()) {
      s->add(A->kwarg, F_PARAM | F_LOCAL);
      s->params.push_back(A->kwarg);
    }
  }

  void stmts(Scope* s, const std::vector<Node*>& v) {
    for (Node* n : v) stmt(s, n);
  }

  void target(Scope* s, Node* t) {
    if (!t) return;
    switch (t->k) {
      case N_NAME:
        s->add(t->s, F_LOCAL);
        break;
      case N_TUPLE:
      case N_LIST:
        for (Node* x : t->a) target(s, x);
        break;
      case N_STAR:
        target(s, t->a[0]);
        break;
      default:
        expr(s, t);
    }
  }

  void stmt(Scope* s, Node* n) {
    switch (n->k) {
      case S_EXPR:
        expr(s, n->a[0]);
        break;
      case S_ASSIGN:
        expr(s, n->a.back());
        for (std::size_t k = 0; k + 1 < n->a.size(); k++) target(s, n->a[k]);
        break;
      case S_AUG:
        expr(s, n->a[1]);
        if (n->a[0]->k == N_NAME) s->add(n->a[0]->s, F_LOCAL | F_USE);
        else expr(s, n->a[0]);
        break;
      case S_ANN:
        if (n->a[1]) {
          expr(s, n->a[1]);
          target(s, n->a[0]);
        } else if (n->a[0]->k == N_NAME) {
          s->add(n->a[0]->s, F_LOCAL);
        }
        break;
      case S_IF:
      case S_WHILE:
        expr(s, n->a[0]);
        stmts(s, n->body);
        stmts(s, n->orelse);
        break;
      case S_FOR:
        expr(s, n->a[1]);
        target(s, n->a[0]);
        stmts(s, n->body);
        stmts(s, n->orelse);
        break;
      case S_DEF: {
        for (Node* d : n->a) expr(s, d);
        for (Node* d : n->args->defaults) expr(s, d);
        for (Node* d : n->args->kwdefaults)
          if (d) expr(s, d);
        s->add(n->s, F_LOCAL);
        Scope* f = child(s, SC_FUNCTION, n, n->s);
        params(f, n->args);
        stmts(f, n->body);
        break;
      }
      case S_CLASS: {
        for (Node* d : n->a) expr(s, d);
        for (Node* b : n->orelse) expr(s, b);
        s->add(n->s, F_LOCAL);
        Scope* c = child(s, SC_CLASS, n, n->s);
        stmts(c, n->body);
        break;
      }
      case S_RETURN:
        if (!n->a.empty()) expr(s, n->a[0]);
        break;
      case S_GLOBAL:
      case S_NONLOCAL:
        for (auto& nm : n->names) {
          if (s->flags.count(nm) && (s->flags[nm] & (F_LOCAL | F_USE | F_PARAM)))
            E.set(n->line, "name '" + nm + "' is used prior to " + (n->k == S_GLOBAL ? "global" : "nonlocal") + " declaration");
          if (n->k == S_NONLOCAL && s->kind == SC_MODULE) E.set(n->line, "nonlocal declaration not allowed at module level");
          s->add(nm, n->k == S_GLOBAL ? F_GLOBAL : F_NONLOCAL);
        }
        break;
      case S_TRY:
        stmts(s, n->body);
        for (Node* h : n->a) {
          if (!h->a.empty()) expr(s, h->a[0]);
          if (!h->s.empty()) s->add(h->s, F_LOCAL);
          stmts(s, h->body);
        }
        stmts(s, n->orelse);
        stmts(s, n->fin);
        break;
      case S_RAISE:
      case S_ASSERT:
        for (Node* x : n->a) expr(s, x);
        break;
      case S_WITH:
        for (Node* it : n->a) {
          expr(s, it->a[0]);
          target(s, it->a[1]);
        }
        stmts(s, n->body);
        break;
      case S_DEL:
        for (Node* t : n->a) target(s, t);
        break;
      case S_IMPORT:
        for (std::size_t k = 0; k < n->names.size(); k++) {
          std::string nm = n->asnames[k].empty() ? n->names[k].substr(0, n->names[k].find('.')) : n->asnames[k];
          s->add(nm, F_LOCAL);
        }
        break;
      case S_FROM:
        for (std::size_t k = 0; k < n->names.size(); k++) {
          if (n->names[k] == "*") {
            if (s->kind != SC_MODULE) E.set(n->line, "import * only allowed at module level");
            continue;
          }
          s->add(n->asnames[k].empty() ? n->names[k] : n->asnames[k], F_LOCAL);
        }
        break;
      default:
        break;
    }
  }

  void comp(Scope* s, Node* n) {
    // the first iterable is evaluated outside
    expr(s, n->body[0]->a[1]);
    Scope* c = child(s, SC_FUNCTION, n, n->k == N_GENEXP ? "<genexpr>" : n->k == N_LISTCOMP ? "<listcomp>" : n->k == N_SETCOMP ? "<setcomp>" : "<dictcomp>");
    c->comprehension = true;
    c->add(".0", F_PARAM | F_LOCAL);
    c->params.push_back(".0");
    if (n->k == N_GENEXP) c->generator = true;
    for (std::size_t k = 0; k < n->body.size(); k++) {
      Node* f = n->body[k];
      if (k > 0) expr(c, f->a[1]);
      target(c, f->a[0]);
      for (std::size_t j = 2; j < f->a.size(); j++) expr(c, f->a[j]);
    }
    expr(c, n->a[0]);
    if (n->a[1]) expr(c, n->a[1]);
  }

  void expr(Scope* s, Node* n) {
    if (!n) return;
    switch (n->k) {
      case N_NAME:
        s->add(n->s, F_USE);
        if (n->s == "super" && s->kind == SC_FUNCTION) s->add("__class__", F_USE);
        break;
      case N_LAMBDA: {
        for (Node* d : n->args->defaults) expr(s, d);
        for (Node* d : n->args->kwdefaults)
          if (d) expr(s, d);
        Scope* f = child(s, SC_FUNCTION, n, "<lambda>");
        params(f, n->args);
        expr(f, n->a[0]);
        break;
      }
      case N_LISTCOMP:
      case N_SETCOMP:
      case N_DICTCOMP:
      case N_GENEXP:
        comp(s, n);
        break;
      case N_YIELD:
      case N_YIELDFROM:
        if (s->kind != SC_FUNCTION) E.set(n->line, "'yield' outside function");
        if (s->comprehension && !s->generator) E.set(n->line, "'yield' inside list comprehension");
        s->generator = true;
        for (Node* x : n->a) expr(s, x);
        break;
      case N_NAMED: {
        // binds in the nearest enclosing non-comprehension scope
        Scope* t = s;
        while (t->comprehension) t = t->parent;
        t->add(n->a[0]->s, F_LOCAL);
        if (t != s) {
          for (Scope* u = s; u != t; u = u->parent) u->add(n->a[0]->s, F_USE);
        }
        expr(s, n->a[1]);
        break;
      }
      default:
        for (Node* x : n->a) expr(s, x);
        for (Node* x : n->body) expr(s, x);
        break;
    }
  }

  // Resolves names; BOUND holds the names local to enclosing function scopes. Returns the free names of S.
  std::set<std::string> analyze(Scope* s, const std::set<std::string>& bound) {
    std::set<std::string> locals;
    for (auto& kv : s->flags) {
      int f = kv.second;
      const std::string& n = kv.first;
      if (f & F_GLOBAL) {
        s->res[n] = R_GLOBAL_EXPLICIT;
      } else if (f & F_NONLOCAL) {
        if (!bound.count(n)) E.set(s->node ? s->node->line : 0, "no binding for nonlocal '" + n + "' found");
        s->res[n] = R_FREE;
      } else if (f & (F_LOCAL | F_PARAM)) {
        s->res[n] = s->kind == SC_FUNCTION ? R_LOCAL : s->kind == SC_CLASS ? R_NAME : R_GLOBAL_IMPLICIT;
        locals.insert(n);
      } else if (s->kind != SC_MODULE && bound.count(n)) {
        s->res[n] = R_FREE;
      } else {
        s->res[n] = s->kind == SC_CLASS ? R_NAME : R_GLOBAL_IMPLICIT;
      }
    }
    std::set<std::string> nb = bound;
    if (s->kind == SC_FUNCTION)
      for (auto& n : locals) nb.insert(n);
    if (s->kind == SC_CLASS) nb.insert("__class__");
    if (s->kind == SC_MODULE) nb.clear();
    std::set<std::string> kidfree;
    for (auto& k : s->kids) {
      auto fr = analyze(k.get(), nb);
      kidfree.insert(fr.begin(), fr.end());
    }
    std::vector<std::string> shadowed;  // class-local names whose enclosing binding the methods capture
    for (auto& n : kidfree) {
      if (s->kind == SC_CLASS && n == "__class__") {
        s->needs_class_cell = true;
        continue;
      }
      auto it = s->res.find(n);
      if (it != s->res.end() && (it->second == R_CELL || it->second == R_FREE)) continue;
      if (s->kind == SC_FUNCTION && it != s->res.end() && it->second == R_LOCAL) {
        it->second = R_CELL;
        continue;
      }
      if (!bound.count(n)) continue;  // a global for the child
      if (s->kind == SC_CLASS && it != s->res.end() && it->second == R_NAME) {
        shadowed.push_back(n);
        continue;
      }
      s->res[n] = R_FREE;
      if (std::find(s->order.begin(), s->order.end(), n) == s->order.end()) s->order.push_back(n);
    }
    std::set<std::string> free;
    for (auto& n : s->order) {
      auto it = s->res.find(n);
      if (it == s->res.end()) continue;
      if (it->second == R_CELL) s->cellvars.push_back(n);
      if (it->second == R_FREE) {
        s->freevars.push_back(n);
        free.insert(n);
      }
    }
    for (auto& n : shadowed) {
      s->freevars.push_back(n);
      free.insert(n);
    }
    if (s->needs_class_cell) s->cellvars.push_back("__class__");
    return free;
  }
};

// ---- code generation ----------------------------------------------------------------------------------------------------
enum FBKind { FB_WHILE, FB_FOR, FB_TRY_EXCEPT, FB_TRY_FINALLY, FB_FINALLY_END, FB_EXCEPT_HANDLER, FB_WITH, FB_WITH_EXIT };

struct FBlock {
  FBKind k;
  int region;  // -1: none
  int cont, brk;
  const std::vector<Node*>* fin = nullptr;
  std::string name;  // an except clause's "as" name
  int region2 = -1;
};

struct Region {
  int handler;  // label
  int depth;
  int nest;
  std::vector<std::pair<int, int>> segs;
  int open = -1;
};

struct Unit {
  Code* code;
  Scope* sc;
  std::vector<int> labels;           // label -> instruction index (-1 unbound)
  std::vector<int> label_depth;      // stack depth at the label (-1 unknown)
  std::vector<FBlock> fb;
  std::vector<Region> regions;
  std::vector<int> active;           // open regions (ids), outermost first
  int depth = 0, maxdepth = 0;
  int line = 0;
  std::map<std::string, int> varidx, cellidx, nameidx;
};

struct Compiler {
  StateImpl* I;
  Err& E;
  ScopeBuilder& SB;
  std::string filename;
  Str* fname;
  std::vector<Unit*> units;
  Unit* u = nullptr;
  // Compile-time inlining (the precompiled-tier seed): module-level functions whose compiled body is a
  // pure leaf (no calls, yields, cells or exception regions) are registered here and spliced into later
  // call sites. Names defined more than once are poisoned up front, so a redefinition cannot make an
  // already-spliced call site call the wrong body.
  std::map<std::string, Code*> inlineable;
  std::set<std::string> inline_poison;

  Compiler(StateImpl* i, Err& e, ScopeBuilder& sb, std::string_view fn) : I(i), E(e), SB(sb), filename(fn) {
    fname = I->intern(fn);
  }

  // ---- emitting ----
  static int effect(int op, int arg, bool jump) {
    switch (op) {
      case NOP: case SWAP: case DELETE_FAST: case DELETE_DEREF: case DELETE_GLOBAL: case DELETE_NAME: case UNARY_NEG:
      case UNARY_POS: case UNARY_NOT: case UNARY_INVERT: case JUMP: case GET_ITER: case LIST_TO_TUPLE: case LOAD_ATTR:
      case YIELD_VALUE: case GET_YIELD_FROM_ITER: case CHECK_EXC_MATCH: case TYPE_OF: case EXIT_SUPPRESS:
        return 0;
      case POP_TOP: case STORE_FAST: case STORE_DEREF: case STORE_GLOBAL: case STORE_NAME: case BINARY_OP: case INPLACE_OP:
      case COMPARE_OP: case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE: case LIST_APPEND: case SET_ADD: case LIST_EXTEND:
      case SET_UPDATE: case DICT_UPDATE: case DICT_MERGE: case BINARY_SUBSCR: case DELETE_ATTR: case RETURN_VALUE:
      case RERAISE: case POP_EXCEPT: case IMPORT_STAR:
        return -1;
      case COPY: case LOAD_CONST: case LOAD_FAST: case LOAD_DEREF: case LOAD_CLOSURE: case LOAD_GLOBAL: case LOAD_NAME:
      case LOAD_CLASSDEREF: case PUSH_EXC_INFO: case IMPORT_NAME: case LOAD_LOCALS:
        return 1;
      case JUMP_IF_FALSE_OR_POP: case JUMP_IF_TRUE_OR_POP:
        return jump ? 0 : -1;
      case FOR_ITER:
        return jump ? -1 : 1;
      case SEND:
        return jump ? -1 : 0;
      case BUILD_LIST: case BUILD_TUPLE: case BUILD_SET: case BUILD_SLICE: case BUILD_STRING:
        return 1 - arg;
      case BUILD_MAP:
        return 1 - 2 * arg;
      case MAP_ADD: case STORE_ATTR: case DELETE_SUBSCR: case MAKE_CLASS:
        return -2;
      case STORE_SUBSCR:
        return -3;
      case FORMAT_VALUE:
        return (arg & 0x100) ? -1 : 0;
      case UNPACK_SEQUENCE:
        return arg - 1;
      case UNPACK_EX:
        return (arg & 0xff) + (arg >> 8);
      case CALL:
        return -arg;
      case CALL_KW:
        return -arg - 1;
      case CALL_EX:
        return -1 - (arg & 1);
      case MAKE_FUNCTION:
        return 1 - 2 - ((arg & 1) + ((arg >> 1) & 1) + ((arg >> 2) & 1));
      case RAISE_VARARGS:
        return -arg;
    }
    return 0;
  }

  int emit(int op, int arg = 0) {
    Instr in;
    in.op = static_cast<std::uint8_t>(op);
    in.aux = 0;
    in.cache = 0;
    in.cached = Value();
    in.cache_key = nullptr;
    in.ver[0] = in.ver[1] = 0;
    in.cache_ok = false;
    in.cached_bound = Value();
    in.bound_self = nullptr;
    in.arg = arg;
    u->code->code.push_back(in);
    u->code->lines.push_back(u->line);
    if (op == JUMP || op == POP_JUMP_IF_FALSE || op == POP_JUMP_IF_TRUE || op == JUMP_IF_FALSE_OR_POP || op == JUMP_IF_TRUE_OR_POP ||
        op == FOR_ITER || op == SEND) {
      int jd = u->depth + effect(op, arg, true);
      if (u->label_depth[arg] < 0) u->label_depth[arg] = jd;
    }
    u->depth += effect(op, arg, false);
    if (u->depth > u->maxdepth) u->maxdepth = u->depth;
    return static_cast<int>(u->code->code.size()) - 1;
  }
  int label() {
    u->labels.push_back(-1);
    u->label_depth.push_back(-1);
    return static_cast<int>(u->labels.size()) - 1;
  }
  void bind(int l) {
    u->labels[l] = static_cast<int>(u->code->code.size());
    if (u->label_depth[l] >= 0) u->depth = u->label_depth[l];
  }
  // After an unconditional transfer the depth is whatever the next bound label says.
  void set_depth(int d) { u->depth = d; }
  int pc() const { return static_cast<int>(u->code->code.size()); }

  int konst(Value v) {
    u->code->consts.push_back(v);
    return static_cast<int>(u->code->consts.size()) - 1;
  }
  int kstr(const std::string& s) { return konst(vobj(I->intern(s))); }
  void load_none() { emit(LOAD_CONST, konst(Value())); }
  int name_index(const std::string& s) {
    auto it = u->nameidx.find(s);
    if (it != u->nameidx.end()) return it->second;
    u->code->names.push_back(I->intern(s));
    int k = static_cast<int>(u->code->names.size()) - 1;
    u->nameidx[s] = k;
    return k;
  }

  // ---- regions (exception table) ----
  int region_open(int handler_label) {
    Region r;
    r.handler = handler_label;
    r.depth = u->depth;
    r.nest = static_cast<int>(u->active.size());
    r.open = pc();
    u->regions.push_back(r);
    int id = static_cast<int>(u->regions.size()) - 1;
    u->active.push_back(id);
    return id;
  }
  void region_pause(int id) {
    Region& r = u->regions[id];
    if (r.open >= 0) {
      if (pc() > r.open) r.segs.push_back({r.open, pc()});
      r.open = -1;
    }
  }
  void region_resume(int id) {
    Region& r = u->regions[id];
    if (r.open < 0) r.open = pc();
  }
  void region_close(int id) {
    region_pause(id);
    for (std::size_t k = 0; k < u->active.size(); k++)
      if (u->active[k] == id) {
        u->active.erase(u->active.begin() + k);
        break;
      }
  }

  // ---- units ----
  Code* begin(Scope* sc, const std::string& name, const std::string& qualname, int line) {
    Unit* nu = new Unit();
    nu->sc = sc;
    Code* c = I->alloc<Code>(K_CODE);
    nu->code = c;
    c->name = I->intern(name);
    c->qualname = I->intern(qualname);
    c->filename = fname;
    c->firstline = line;
    nu->line = line;
    units.push_back(nu);
    u = nu;
    // locals: parameters first, then other locals in order of appearance
    if (sc && sc->kind == SC_FUNCTION) {
      for (auto& p : sc->params) {
        u->varidx[p] = static_cast<int>(c->varnames.size());
        c->varnames.push_back(I->intern(p));
      }
      for (auto& n : sc->order) {
        auto it = sc->res.find(n);
        if (it != sc->res.end() && (it->second == R_LOCAL || it->second == R_CELL) && !u->varidx.count(n)) {
          u->varidx[n] = static_cast<int>(c->varnames.size());
          c->varnames.push_back(I->intern(n));
        }
      }
    }
    if (sc) {
      for (auto& n : sc->cellvars) {
        u->cellidx[n] = static_cast<int>(c->cellvars.size());
        c->cellvars.push_back(I->intern(n));
        auto pit = std::find(sc->params.begin(), sc->params.end(), n);
        c->cell2arg.push_back(pit == sc->params.end() ? -1 : static_cast<int>(u->varidx[n]));
      }
      for (auto& n : sc->freevars) {
        u->cellidx[n] = static_cast<int>(c->cellvars.size() + c->freevars.size());
        c->freevars.push_back(I->intern(n));
      }
    }
    return c;
  }
  Code* end() {
    Unit* d = u;
    Code* c = d->code;
    for (Instr& in : c->code) {
      if (in.op == JUMP || in.op == POP_JUMP_IF_FALSE || in.op == POP_JUMP_IF_TRUE || in.op == JUMP_IF_FALSE_OR_POP ||
          in.op == JUMP_IF_TRUE_OR_POP || in.op == FOR_ITER || in.op == SEND)
        in.arg = d->labels[in.arg];
    }
    std::vector<std::pair<int, ExcEntry>> ents;
    for (Region& r : d->regions) {
      if (r.open >= 0) r.segs.push_back({r.open, pc()});
      for (auto& s : r.segs) {
        if (s.second <= s.first) continue;
        ExcEntry e;
        e.start = s.first;
        e.end = s.second;
        e.handler = d->labels[r.handler];
        e.depth = r.depth;
        ents.push_back({r.nest, e});
      }
    }
    std::stable_sort(ents.begin(), ents.end(), [](const std::pair<int, ExcEntry>& a, const std::pair<int, ExcEntry>& b) { return a.first > b.first; });
    for (auto& e : ents) c->excs.push_back(e.second);
    c->stacksize = d->maxdepth + 2;
    units.pop_back();
    delete d;
    u = units.empty() ? nullptr : units.back();
    return c;
  }

  // ---- names ----
  Resolved resolve(const std::string& n) {
    auto it = u->sc->res.find(n);
    if (it == u->sc->res.end()) return u->sc->kind == SC_CLASS ? R_NAME : u->sc->kind == SC_MODULE ? R_GLOBAL_IMPLICIT : R_GLOBAL_IMPLICIT;
    return it->second;
  }
  void name_op(const std::string& n, int what) {  // 0 load, 1 store, 2 delete
    Resolved r = resolve(n);
    if (u->sc->kind == SC_MODULE) r = r == R_GLOBAL_EXPLICIT ? r : R_GLOBAL_IMPLICIT;
    switch (r) {
      case R_LOCAL:
        emit(what == 0 ? LOAD_FAST : what == 1 ? STORE_FAST : DELETE_FAST, u->varidx[n]);
        return;
      case R_CELL:
      case R_FREE: {
        auto it = u->cellidx.find(n);
        if (u->sc->kind == SC_CLASS) {
          if (what == 0) {
            emit(LOAD_CLASSDEREF, it->second | (name_index(n) << 16));
            return;
          }
        }
        emit(what == 0 ? LOAD_DEREF : what == 1 ? STORE_DEREF : DELETE_DEREF, it->second);
        return;
      }
      case R_GLOBAL_EXPLICIT:
      case R_GLOBAL_IMPLICIT:
        if (u->sc->kind == SC_CLASS && r == R_GLOBAL_IMPLICIT) break;
        emit(what == 0 ? LOAD_GLOBAL : what == 1 ? STORE_GLOBAL : DELETE_GLOBAL, name_index(n));
        return;
      case R_NAME:
        break;
    }
    emit(what == 0 ? LOAD_NAME : what == 1 ? STORE_NAME : DELETE_NAME, name_index(n));
  }

  // ---- statements ----
  void body(const std::vector<Node*>& v) {
    for (Node* n : v) {
      if (E.failed) return;
      stmt(n);
    }
  }

  void stmt(Node* n) {
    u->line = n->line;
    switch (n->k) {
      case S_EXPR:
        expr(n->a[0]);
        emit(POP_TOP);
        break;
      case S_ASSIGN: {
        expr(n->a.back());
        for (std::size_t k = 0; k + 1 < n->a.size(); k++) {
          if (k + 2 < n->a.size()) emit(COPY, 1);
          store(n->a[k]);
        }
        break;
      }
      case S_AUG:
        aug(n);
        break;
      case S_ANN:
        if (n->a[1]) {
          expr(n->a[1]);
          store(n->a[0]);
        }
        break;
      case S_IF: {
        int els = label(), done = label();
        cond_jump(n->a[0], false, els);
        body(n->body);
        if (!n->orelse.empty()) {
          int d = u->depth;
          emit(JUMP, done);
          bind(els);
          set_depth(d);
          body(n->orelse);
        } else {
          bind(els);
        }
        bind(done);
        break;
      }
      case S_WHILE: {
        int top = label(), els = label(), brk = label();
        bind(top);
        cond_jump(n->a[0], false, els);
        u->fb.push_back(FBlock{FB_WHILE, -1, top, brk, nullptr, ""});
        body(n->body);
        u->fb.pop_back();
        emit(JUMP, top);
        bind(els);
        body(n->orelse);
        bind(brk);
        break;
      }
      case S_FOR: {
        int top = label(), els = label(), brk = label();
        expr(n->a[1]);
        emit(GET_ITER);
        bind(top);
        emit(FOR_ITER, els);
        store(n->a[0]);
        u->fb.push_back(FBlock{FB_FOR, -1, top, brk, nullptr, ""});
        body(n->body);
        u->fb.pop_back();
        emit(JUMP, top);
        bind(els);
        body(n->orelse);
        bind(brk);
        break;
      }
      case S_BREAK:
      case S_CONTINUE:
        loop_exit(n->k == S_BREAK, n->line);
        break;
      case S_PASS:
        break;
      case S_RETURN:
        if (u->sc->kind != SC_FUNCTION) {
          E.set(n->line, "'return' outside function");
          return;
        }
        if (n->a.empty())
          load_none();
        else
          expr(n->a[0]);
        {
          std::vector<int> paused;
          int d = u->depth;
          unwind_blocks(-1, true, paused);
          emit(RETURN_VALUE);
          set_depth(d - 1);
          for (int r : paused) region_resume(r);
        }
        break;
      case S_GLOBAL:
      case S_NONLOCAL:
        break;
      case S_DEF:
        funcdef(n);
        break;
      case S_CLASS:
        classdef(n);
        break;
      case S_TRY:
        if (!n->fin.empty())
          try_finally(n);
        else
          try_except(n);
        break;
      case S_RAISE:
        for (Node* x : n->a) expr(x);
        emit(RAISE_VARARGS, static_cast<int>(n->a.size()));
        break;
      case S_WITH:
        with(n, 0);
        break;
      case S_DEL:
        for (Node* t : n->a) del(t);
        break;
      case S_ASSERT: {
        int ok = label();
        cond_jump(n->a[0], true, ok);
        emit(LOAD_GLOBAL, name_index("AssertionError"));
        if (n->a.size() > 1) {
          expr(n->a[1]);
          emit(CALL, 1);
        }
        emit(RAISE_VARARGS, 1);
        bind(ok);
        set_depth(u->depth);
        break;
      }
      case S_IMPORT:
        for (std::size_t k = 0; k < n->names.size(); k++) {
          const std::string& m = n->names[k];
          if (n->asnames[k].empty()) {
            std::string top = m.substr(0, m.find('.'));
            emit(IMPORT_NAME, name_index(top));
            name_op(top, 1);
          } else {
            emit(IMPORT_NAME, name_index(m));
            name_op(n->asnames[k], 1);
          }
        }
        break;
      case S_FROM:
        emit(IMPORT_NAME, name_index(n->s));
        if (n->names.size() == 1 && n->names[0] == "*") {
          emit(IMPORT_STAR);
          break;
        }
        for (std::size_t k = 0; k < n->names.size(); k++) {
          emit(COPY, 1);
          emit(LOAD_ATTR, name_index(n->names[k]));
          name_op(n->asnames[k].empty() ? n->names[k] : n->asnames[k], 1);
        }
        emit(POP_TOP);
        break;
      default:
        E.set(n->line, "unsupported statement");
    }
  }

  // Leaves the fblocks down to (not including) index STOP for a return (preserve: the value is on top) or a break.
  void unwind_blocks(int stop, bool preserve, std::vector<int>& paused) {
    std::vector<FBlock> saved = u->fb;
    while (static_cast<int>(u->fb.size()) > stop + 1) {
      FBlock b = u->fb.back();
      u->fb.pop_back();
      for (int rg : {b.region, b.region2})
        if (rg >= 0 && u->regions[rg].open >= 0) {
          region_pause(rg);
          paused.push_back(rg);
        }
      switch (b.k) {
        case FB_WHILE:
        case FB_TRY_EXCEPT:
          break;
        case FB_FOR:
          if (preserve) emit(SWAP, 2);
          emit(POP_TOP);
          break;
        case FB_TRY_FINALLY: {
          int d = u->depth;
          body(*b.fin);
          set_depth(d);
          break;
        }
        case FB_FINALLY_END:
          if (preserve) {
            emit(SWAP, 2);
            emit(POP_TOP);
            emit(SWAP, 2);
          } else {
            emit(POP_TOP);
          }
          emit(POP_EXCEPT);
          break;
        case FB_EXCEPT_HANDLER:
          if (preserve) emit(SWAP, 2);
          emit(POP_EXCEPT);
          if (!b.name.empty()) {
            load_none();
            name_op(b.name, 1);
            name_op(b.name, 2);
          }
          break;
        case FB_WITH:
          if (preserve) emit(SWAP, 2);
          load_none();
          load_none();
          load_none();
          emit(CALL, 3);
          emit(POP_TOP);
          break;
        case FB_WITH_EXIT:
          break;
      }
    }
    u->fb = saved;
  }

  void loop_exit(bool brk, int line) {
    int k = static_cast<int>(u->fb.size()) - 1;
    while (k >= 0 && u->fb[k].k != FB_WHILE && u->fb[k].k != FB_FOR) k--;
    if (k < 0) {
      E.set(line, brk ? "'break' outside loop" : "'continue' not properly in loop");
      return;
    }
    int d = u->depth;
    std::vector<int> paused;
    unwind_blocks(k, false, paused);
    FBlock& L = u->fb[k];
    if (brk && L.k == FB_FOR) emit(POP_TOP);
    emit(JUMP, brk ? L.brk : L.cont);
    set_depth(d);
    for (int r : paused) region_resume(r);
  }

  void try_except(Node* n) {
    int handler = label(), els = label(), done = label();
    int d0 = u->depth;
    int reg = region_open(handler);
    u->fb.push_back(FBlock{FB_TRY_EXCEPT, reg, -1, -1, nullptr, ""});
    body(n->body);
    u->fb.pop_back();
    region_close(reg);
    emit(JUMP, els);
    // handler: [exc]
    bind(handler);
    set_depth(d0 + 1);
    emit(PUSH_EXC_INFO);  // [prev, exc]
    int cleanup = label();
    set_depth(d0 + 1);
    int creg = -1;
    {
      // the cleanup region covers the clause tests and bodies: [prev] is below
      int save = u->depth;
      u->depth = d0 + 1;
      creg = region_open(cleanup);
      u->depth = save;
    }
    for (Node* h : n->a) {
      u->line = h->line;
      int next = label();
      if (!h->a.empty()) {
        expr(h->a[0]);
        emit(CHECK_EXC_MATCH);  // [prev, exc, bool]: the type popped
        emit(POP_JUMP_IF_FALSE, next);
      }
      // [prev, exc]
      if (!h->s.empty())
        name_op(h->s, 1);
      else
        emit(POP_TOP);
      // [prev]
      int named_cleanup = -1, nreg = -1;
      if (!h->s.empty()) {
        named_cleanup = label();
        nreg = region_open(named_cleanup);
      }
      u->fb.push_back(FBlock{FB_EXCEPT_HANDLER, nreg, -1, -1, nullptr, h->s, creg});
      body(h->body);
      u->fb.pop_back();
      if (nreg >= 0) region_close(nreg);
      emit(POP_EXCEPT);  // []
      if (!h->s.empty()) {
        load_none();
        name_op(h->s, 1);
        name_op(h->s, 2);
      }
      emit(JUMP, done);
      if (nreg >= 0) {
        // an exception in a named clause's body: clear the name, then the cleanup below
        bind(named_cleanup);
        set_depth(d0 + 2);  // [prev, exc2]
        load_none();
        name_op(h->s, 1);
        name_op(h->s, 2);
        emit(RERAISE);
      }
      bind(next);
      set_depth(d0 + 2);  // [prev, exc]
    }
    emit(RERAISE);  // no clause matched
    region_close(creg);
    bind(cleanup);
    set_depth(d0 + 2);  // [prev, exc2]
    emit(SWAP, 2);
    emit(POP_EXCEPT);
    emit(RERAISE);
    bind(els);
    set_depth(d0);
    body(n->orelse);
    bind(done);
    set_depth(d0);
  }

  void try_finally(Node* n) {
    int handler = label(), done = label();
    int d0 = u->depth;
    int reg = region_open(handler);
    u->fb.push_back(FBlock{FB_TRY_FINALLY, reg, -1, -1, &n->fin, ""});
    if (!n->a.empty())
      try_except(n);
    else
      body(n->body);
    u->fb.pop_back();
    region_close(reg);
    body(n->fin);
    emit(JUMP, done);
    bind(handler);
    set_depth(d0 + 1);
    emit(PUSH_EXC_INFO);  // [prev, exc]
    int cleanup = label();
    int save = u->depth;
    u->depth = d0 + 1;
    int creg = region_open(cleanup);
    u->depth = save;
    u->fb.push_back(FBlock{FB_FINALLY_END, creg, -1, -1, nullptr, ""});
    body(n->fin);
    u->fb.pop_back();
    region_close(creg);
    emit(SWAP, 2);
    emit(POP_EXCEPT);
    emit(RERAISE);
    bind(cleanup);
    set_depth(d0 + 2);
    emit(SWAP, 2);
    emit(POP_EXCEPT);
    emit(RERAISE);
    bind(done);
    set_depth(d0);
  }

  void with(Node* n, std::size_t item) {
    if (item >= n->a.size()) {
      body(n->body);
      return;
    }
    Node* it = n->a[item];
    u->line = it->line;
    int handler = label(), done = label();
    expr(it->a[0]);
    emit(COPY, 1);
    emit(LOAD_ATTR, name_index("__exit__"));
    emit(SWAP, 2);
    emit(LOAD_ATTR, name_index("__enter__"));
    emit(CALL, 0);  // [exit, entered]
    int d1 = u->depth - 1;
    int save = u->depth;
    u->depth = d1;
    int reg = region_open(handler);
    u->depth = save;
    if (it->a[1])
      store(it->a[1]);
    else
      emit(POP_TOP);
    u->fb.push_back(FBlock{FB_WITH, reg, -1, -1, nullptr, ""});
    with(n, item + 1);
    u->fb.pop_back();
    region_close(reg);
    u->line = it->line;
    load_none();
    load_none();
    load_none();
    emit(CALL, 3);
    emit(POP_TOP);
    emit(JUMP, done);
    bind(handler);
    set_depth(d1 + 1);       // [exit, exc]
    emit(PUSH_EXC_INFO);     // [exit, prev, exc]
    int cleanup = label();
    save = u->depth;
    u->depth = d1 + 1;
    int creg = region_open(cleanup);
    u->depth = save;
    emit(COPY, 3);
    emit(COPY, 2);
    emit(TYPE_OF);
    emit(COPY, 3);
    load_none();
    emit(CALL, 3);           // [exit, prev, exc, res]
    emit(EXIT_SUPPRESS);
    int suppress = label();
    emit(POP_JUMP_IF_TRUE, suppress);
    emit(SWAP, 2);
    emit(POP_EXCEPT);
    emit(RERAISE);
    bind(suppress);
    set_depth(d1 + 2);  // [exit, prev, exc]
    emit(POP_TOP);
    emit(POP_EXCEPT);
    emit(POP_TOP);
    region_close(creg);
    emit(JUMP, done);
    bind(cleanup);
    set_depth(d1 + 2);  // [exit, prev, exc2]
    emit(SWAP, 2);
    emit(POP_EXCEPT);
    emit(RERAISE);
    bind(done);
    set_depth(d1 - 1);
  }

  void funcdef(Node* n) {
    for (Node* d : n->a) expr(d);
    make_function(n, n->args, n->s);
    for (std::size_t k = 0; k < n->a.size(); k++) emit(CALL, 1);
    name_op(n->s, 1);
  }

  std::string qualname_of(const std::string& name) {
    std::string q;
    // enclosing function scopes add .<locals>
    if (u->sc->kind == SC_FUNCTION)
      q = std::string(u->code->qualname->view()) + ".<locals>.";
    else if (u->sc->kind == SC_CLASS)
      q = std::string(u->code->qualname->view()) + ".";
    return q + name;
  }

  void make_function(Node* n, Args* A, const std::string& name) {
    Scope* sc = SB.of[n];
    int flags = 0;
    if (!A->defaults.empty()) {
      for (Node* d : A->defaults) expr(d);
      emit(BUILD_TUPLE, static_cast<int>(A->defaults.size()));
      flags |= 1;
    }
    int nkw = 0;
    for (std::size_t k = 0; k < A->kwonly.size(); k++)
      if (A->kwdefaults[k]) {
        emit(LOAD_CONST, kstr(A->kwonly[k]));
        expr(A->kwdefaults[k]);
        nkw++;
      }
    if (nkw) {
      emit(BUILD_MAP, nkw);
      flags |= 2;
    }
    std::string qn = qualname_of(name);
    if (!sc->freevars.empty()) {
      for (auto& fv : sc->freevars) closure_load(fv);
      emit(BUILD_TUPLE, static_cast<int>(sc->freevars.size()));
      flags |= 4;
    }
    Code* c = function_code(n, A, sc, name, qn);
    if (E.failed) return;
    if (u->sc->kind == SC_MODULE && n->k == S_DEF && n->a.empty() && !inline_poison.count(name) && !inlineable.count(name) && pure_leaf(c))
      inlineable[name] = c;  // n->a empty: no decorators (a decorator replaces the name)
    emit(LOAD_CONST, konst(vobj(c)));
    emit(LOAD_CONST, kstr(qn));
    emit(MAKE_FUNCTION, flags);
  }

  void closure_load(const std::string& fv) {
    auto it = u->cellidx.find(fv);
    if (it == u->cellidx.end()) {
      E.set(u->line, "internal: no cell for '" + fv + "'");
      return;
    }
    emit(LOAD_CLOSURE, it->second);
  }

  Code* function_code(Node* n, Args* A, Scope* sc, const std::string& name, const std::string& qn) {
    Code* c = begin(sc, name, qn, n->line);
    c->argcount = static_cast<int>(A->pos.size());
    c->kwonlycount = static_cast<int>(A->kwonly.size());
    if (!A->vararg.empty()) c->flags |= CO_VARARGS;
    if (!A->kwarg.empty()) c->flags |= CO_VARKW;
    if (sc->generator) c->flags |= CO_GENERATOR;
    if (n->k == N_LAMBDA) {
      expr(n->a[0]);
      if (!sc->generator) {
        emit(RETURN_VALUE);
      } else {
        emit(POP_TOP);
        load_none();
        emit(RETURN_VALUE);
      }
    } else {
      body(n->body);
      load_none();
      emit(RETURN_VALUE);
    }
    return end();
  }

  void classdef(Node* n) {
    for (Node* d : n->a) expr(d);
    Scope* sc = SB.of[n];
    std::string qn = qualname_of(n->s);
    emit(LOAD_CONST, kstr(n->s));
    for (Node* b : n->orelse) expr(b);
    emit(BUILD_TUPLE, static_cast<int>(n->orelse.size()));
    int flags = 0;
    if (!sc->freevars.empty()) {
      for (auto& fv : sc->freevars) closure_load(fv);
      emit(BUILD_TUPLE, static_cast<int>(sc->freevars.size()));
      flags |= 4;
    }
    Code* c = begin(sc, n->s, qn, n->line);
    c->flags |= CO_NAMES;
    emit(LOAD_NAME, name_index("__name__"));
    emit(STORE_NAME, name_index("__module__"));
    emit(LOAD_CONST, kstr(qn));
    emit(STORE_NAME, name_index("__qualname__"));
    body(n->body);
    if (sc->needs_class_cell) {
      emit(LOAD_CLOSURE, u->cellidx["__class__"]);
      emit(STORE_NAME, name_index("__classcell__"));
    }
    emit(LOAD_LOCALS);
    emit(RETURN_VALUE);
    c = end();
    if (E.failed) return;
    emit(LOAD_CONST, konst(vobj(c)));
    emit(LOAD_CONST, kstr(qn));
    emit(MAKE_FUNCTION, flags);
    emit(CALL, 0);
    emit(MAKE_CLASS);
    for (std::size_t k = 0; k < n->a.size(); k++) emit(CALL, 1);
    name_op(n->s, 1);
  }

  void aug(Node* n) {
    Node* t = n->a[0];
    if (t->k == N_NAME) {
      name_op(t->s, 0);
      expr(n->a[1]);
      emit(INPLACE_OP, n->op);
      name_op(t->s, 1);
    } else if (t->k == N_ATTR) {
      expr(t->a[0]);
      emit(COPY, 1);
      emit(LOAD_ATTR, name_index(t->s));
      expr(n->a[1]);
      emit(INPLACE_OP, n->op);
      emit(SWAP, 2);
      emit(STORE_ATTR, name_index(t->s));
    } else {
      expr(t->a[0]);
      expr(t->a[1]);
      emit(COPY, 2);
      emit(COPY, 2);
      emit(BINARY_SUBSCR);
      expr(n->a[1]);
      emit(INPLACE_OP, n->op);
      emit(SWAP, 3);
      emit(SWAP, 2);
      emit(STORE_SUBSCR);
    }
  }

  void store(Node* t) {
    switch (t->k) {
      case N_NAME:
        name_op(t->s, 1);
        break;
      case N_ATTR:
        expr(t->a[0]);
        emit(STORE_ATTR, name_index(t->s));
        break;
      case N_SUB:
        expr(t->a[0]);
        expr(t->a[1]);
        emit(STORE_SUBSCR);
        break;
      case N_TUPLE:
      case N_LIST: {
        int star = -1;
        for (std::size_t k = 0; k < t->a.size(); k++)
          if (t->a[k]->k == N_STAR) {
            if (star >= 0) {
              E.set(t->line, "multiple starred expressions in assignment");
              return;
            }
            star = static_cast<int>(k);
          }
        if (star < 0) {
          emit(UNPACK_SEQUENCE, static_cast<int>(t->a.size()));
        } else {
          int after = static_cast<int>(t->a.size()) - star - 1;
          emit(UNPACK_EX, star | (after << 8));
        }
        for (Node* x : t->a) store(x->k == N_STAR ? x->a[0] : x);
        break;
      }
      case N_STAR:
        E.set(t->line, "starred assignment target must be in a list or tuple");
        break;
      default:
        E.set(t->line, "cannot assign to expression");
    }
  }

  void del(Node* t) {
    switch (t->k) {
      case N_NAME:
        name_op(t->s, 2);
        break;
      case N_ATTR:
        expr(t->a[0]);
        emit(DELETE_ATTR, name_index(t->s));
        break;
      case N_SUB:
        expr(t->a[0]);
        expr(t->a[1]);
        emit(DELETE_SUBSCR);
        break;
      case N_TUPLE:
      case N_LIST:
        for (Node* x : t->a) del(x);
        break;
      default:
        E.set(t->line, "cannot delete expression");
    }
  }

  // Jumps to TARGET when N's truth equals WHEN (and/or/not are folded into the jumps).
  void cond_jump(Node* n, bool when, int target) {
    if (n->k == N_UNARY && n->op == UNARY_NOT) {
      cond_jump(n->a[0], !when, target);
      return;
    }
    if (n->k == N_BOOL) {
      bool is_or = n->op == 1;
      if (is_or == when) {
        for (Node* x : n->a) cond_jump(x, when, target);
      } else {
        int skip = label();
        for (std::size_t k = 0; k + 1 < n->a.size(); k++) cond_jump(n->a[k], !when, skip);
        cond_jump(n->a.back(), when, target);
        bind(skip);
      }
      return;
    }
    expr(n);
    emit(when ? POP_JUMP_IF_TRUE : POP_JUMP_IF_FALSE, target);
  }

  // ---- expressions ----
  void expr(Node* n) {
    if (E.failed || !n) return;
    int save_line = u->line;
    u->line = n->line;
    switch (n->k) {
      case N_NAME:
        name_op(n->s, 0);
        break;
      case N_CONST:
        emit(LOAD_CONST, konst(const_value(n)));
        break;
      case N_FSTR: {
        int cnt = 0;
        for (Node* p : n->a) {
          if (p->k == N_CONST) {
            emit(LOAD_CONST, konst(const_value(p)));
          } else {
            expr(p->a[0]);
            int arg = p->op;
            if (p->a[1]) {
              expr(p->a[1]);
              arg |= 0x100;
            }
            emit(FORMAT_VALUE, arg);
          }
          cnt++;
        }
        if (cnt == 0)
          emit(LOAD_CONST, kstr(""));
        else if (cnt > 1 || n->a[0]->k != N_CONST)
          emit(BUILD_STRING, cnt);
        break;
      }
      case N_BIN:
        expr(n->a[0]);
        expr(n->a[1]);
        emit(BINARY_OP, n->op);
        break;
      case N_UNARY:
        expr(n->a[0]);
        emit(n->op);
        break;
      case N_BOOL: {
        int done = label();
        for (std::size_t k = 0; k < n->a.size(); k++) {
          expr(n->a[k]);
          if (k + 1 < n->a.size()) emit(n->op == 1 ? JUMP_IF_TRUE_OR_POP : JUMP_IF_FALSE_OR_POP, done);
        }
        bind(done);
        break;
      }
      case N_CMP: {
        expr(n->a[0]);
        if (n->ops.size() == 1) {
          expr(n->a[1]);
          emit(COMPARE_OP, n->ops[0]);
          break;
        }
        int cleanup = label(), done = label();
        for (std::size_t k = 0; k < n->ops.size(); k++) {
          expr(n->a[k + 1]);
          if (k + 1 < n->ops.size()) {
            emit(SWAP, 2);
            emit(COPY, 2);
            emit(COMPARE_OP, n->ops[k]);
            emit(JUMP_IF_FALSE_OR_POP, cleanup);
          } else {
            emit(COMPARE_OP, n->ops[k]);
          }
        }
        int d = u->depth;
        emit(JUMP, done);
        bind(cleanup);
        emit(SWAP, 2);
        emit(POP_TOP);
        bind(done);
        set_depth(d);
        break;
      }
      case N_IFEXP: {
        int els = label(), done = label();
        cond_jump(n->a[0], false, els);
        expr(n->a[1]);
        int d = u->depth;
        emit(JUMP, done);
        bind(els);
        expr(n->a[2]);
        bind(done);
        set_depth(d);
        break;
      }
      case N_LAMBDA:
        make_function(n, n->args, "<lambda>");
        break;
      case N_CALL:
        call(n);
        break;
      case N_ATTR:
        expr(n->a[0]);
        emit(LOAD_ATTR, name_index(n->s));
        break;
      case N_SUB:
        expr(n->a[0]);
        expr(n->a[1]);
        emit(BINARY_SUBSCR);
        break;
      case N_SLICE:
        for (int k = 0; k < 3; k++) {
          if (n->a[k])
            expr(n->a[k]);
          else
            load_none();
        }
        emit(BUILD_SLICE, 3);
        break;
      case N_STAR:
        E.set(n->line, "can't use starred expression here");
        break;
      case N_LIST:
      case N_TUPLE:
      case N_SET:
        sequence(n);
        break;
      case N_DICT: {
        bool any_star = false;
        for (std::size_t k = 0; k < n->a.size(); k += 2)
          if (!n->a[k]) any_star = true;
        if (!any_star) {
          for (Node* x : n->a) expr(x);
          emit(BUILD_MAP, static_cast<int>(n->a.size() / 2));
        } else {
          emit(BUILD_MAP, 0);
          for (std::size_t k = 0; k < n->a.size(); k += 2) {
            if (!n->a[k]) {
              expr(n->a[k + 1]);
              emit(DICT_UPDATE, 1);
            } else {
              expr(n->a[k]);
              expr(n->a[k + 1]);
              emit(MAP_ADD, 1);
            }
          }
        }
        break;
      }
      case N_LISTCOMP:
      case N_SETCOMP:
      case N_DICTCOMP:
      case N_GENEXP:
        comprehension(n);
        break;
      case N_YIELD:
        if (n->a.empty())
          load_none();
        else
          expr(n->a[0]);
        emit(YIELD_VALUE, 0);
        break;
      case N_YIELDFROM: {
        expr(n->a[0]);
        emit(GET_YIELD_FROM_ITER);
        load_none();
        int top = label(), done = label();
        bind(top);
        emit(SEND, done);
        emit(YIELD_VALUE, 1);
        emit(JUMP, top);
        bind(done);
        break;
      }
      case N_NAMED:
        expr(n->a[1]);
        emit(COPY, 1);
        name_op(n->a[0]->s, 1);
        break;
      default:
        E.set(n->line, "unsupported expression");
    }
    u->line = save_line;
  }

  Value const_value(Node* n) {
    switch (n->op) {
      case C_NONE: return Value();
      case C_TRUE: return Value::boolean(true);
      case C_FALSE: return Value::boolean(false);
      case C_INT: return Value::integer(n->iv);
      case C_BIGINT: return parse_big_digits(I, n->s, static_cast<int>(n->iv));
      case C_FLOAT: return Value::number(n->fv);
      case C_STR: return vobj(I->intern(n->s));
      case C_ELLIPSIS: return vobj(I->intern("Ellipsis"));  // a marker string; slice 1 has no Ellipsis object
    }
    return Value();
  }

  void sequence(Node* n) {
    bool star = false;
    for (Node* x : n->a)
      if (x->k == N_STAR) star = true;
    if (!star) {
      for (Node* x : n->a) expr(x);
      emit(n->k == N_LIST ? BUILD_LIST : n->k == N_TUPLE ? BUILD_TUPLE : BUILD_SET, static_cast<int>(n->a.size()));
      return;
    }
    emit(n->k == N_SET ? BUILD_SET : BUILD_LIST, 0);
    for (Node* x : n->a) {
      if (x->k == N_STAR) {
        expr(x->a[0]);
        emit(n->k == N_SET ? SET_UPDATE : LIST_EXTEND, 1);
      } else {
        expr(x);
        emit(n->k == N_SET ? SET_ADD : LIST_APPEND, 1);
      }
    }
    if (n->k == N_TUPLE) emit(LIST_TO_TUPLE);
  }

  static bool inlineable_op(int op) {
    switch (op) {
      case NOP: case COPY: case SWAP: case LOAD_CONST: case LOAD_FAST: case STORE_FAST: case DELETE_FAST:
      case LOAD_GLOBAL: case STORE_GLOBAL: case DELETE_GLOBAL: case LOAD_NAME: case STORE_NAME: case DELETE_NAME:
      case BINARY_OP: case INPLACE_OP: case UNARY_NEG: case UNARY_POS: case UNARY_NOT: case UNARY_INVERT:
      case COMPARE_OP: case JUMP: case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE: case JUMP_IF_FALSE_OR_POP:
      case JUMP_IF_TRUE_OR_POP: case GET_ITER: case FOR_ITER: case BUILD_LIST: case BUILD_TUPLE: case BUILD_SET:
      case BUILD_MAP: case BUILD_SLICE: case BUILD_STRING: case LIST_APPEND: case SET_ADD: case MAP_ADD:
      case LIST_EXTEND: case SET_UPDATE: case DICT_UPDATE: case DICT_MERGE: case LIST_TO_TUPLE:
      case FORMAT_VALUE: case UNPACK_SEQUENCE: case UNPACK_EX: case BINARY_SUBSCR: case STORE_SUBSCR:
      case DELETE_SUBSCR: case LOAD_ATTR: case STORE_ATTR: case DELETE_ATTR: case POP_TOP: case RETURN_VALUE:
        return true;
      default: return false;
    }
  }
  // A pure leaf: small, exact-arity, no defaults, no cells, no exception regions, no calls or yields
  // (so splicing cannot suspend, and a raise unwinds through the caller's handler as before).
  static bool pure_leaf(Code* c) {
    if (c->flags & (CO_VARARGS | CO_VARKW | CO_GENERATOR | 1 | 2)) return false;
    if (c->code.size() > 64 || !c->excs.empty() || !c->cellvars.empty() || !c->freevars.empty()) return false;
    for (const Instr& in : c->code)
      if (!inlineable_op(in.op)) return false;
    return true;
  }
  static bool is_jump_op(int op) {
    return op == JUMP || op == POP_JUMP_IF_FALSE || op == POP_JUMP_IF_TRUE || op == JUMP_IF_FALSE_OR_POP ||
           op == JUMP_IF_TRUE_OR_POP || op == FOR_ITER;
  }
  // Stack depth at each callee instruction (locals excluded), by fixpoint over fall-through and jumps.
  static std::vector<int> callee_depths(Code* c) {
    std::vector<int> d(c->code.size() + 1, -1);
    d[0] = 0;
    bool changed = true;
    while (changed) {
      changed = false;
      for (std::size_t i = 0; i < c->code.size(); i++) {
        if (d[i] < 0) continue;
        const Instr& in = c->code[i];
        auto relax = [&](std::size_t j, int v) {
          // First assignment wins: in well-formed code every path agrees, and reassigning on a
          // disagreement would loop forever.
          if (j <= c->code.size() && d[j] < 0) { d[j] = v; changed = true; }
        };
        if (in.op != JUMP) relax(i + 1, d[i] + effect(in.op, in.arg, false));
        if (is_jump_op(in.op)) relax(static_cast<std::size_t>(in.arg), d[i] + effect(in.op, in.arg, true));
      }
    }
    return d;
  }
  // Splice a registered pure leaf into the current unit: evaluate the arguments, store them into fresh
  // locals, then copy the callee body with locals, constants, names and jumps relocated. RETURN_VALUE
  // becomes a jump to the continuation, so the call leaves exactly one value on the stack.
  bool try_inline(Node* n) {
    Node* f = n->a[0];
    if (f->k != N_NAME || u->sc->kind == SC_CLASS) return false;
    int npos = static_cast<int>(n->a.size()) - 1;
    for (int k = 1; k <= npos; k++)
      if (n->a[static_cast<std::size_t>(k)]->k == N_STAR) return false;
    for (int k = 1; k <= npos; k++)
      if (n->a[static_cast<std::size_t>(k)]->k == N_KW) return false;
    auto it = inlineable.find(f->s);
    if (it == inlineable.end()) return false;
    Code* c = it->second;
    if (c->argcount != npos || !pure_leaf(c)) return false;
    int offset = static_cast<int>(u->code->varnames.size());
    u->code->varnames.insert(u->code->varnames.end(), c->varnames.begin(), c->varnames.end());
    for (int k = 1; k <= npos; k++) expr(n->a[static_cast<std::size_t>(k)]);
    for (int k = npos - 1; k >= 0; k--) emit(STORE_FAST, offset + k);
    int base_depth = u->depth;
    std::vector<int> d = callee_depths(c);
    int done = label();
    u->label_depth[static_cast<std::size_t>(done)] = base_depth + 1;
    // Jump targets become caller labels (end() resolves every jump through the label table, so
    // absolute PCs would be re-resolved). A target's label is bound when the splice reaches it.
    std::map<int, int> target_label;
    std::set<int> bound_targets;
    auto label_for = [&](int callee_pc) -> int {
      auto it = target_label.find(callee_pc);
      if (it != target_label.end()) return it->second;
      int l = label();
      target_label[callee_pc] = l;
      return l;
    };
    for (const Instr& src : c->code)  // pre-create, so backward targets bind on the first pass
      if (is_jump_op(src.op)) label_for(src.arg);
    for (std::size_t i = 0; i < c->code.size(); i++) {
      if (target_label.count(static_cast<int>(i)) && !bound_targets.count(static_cast<int>(i))) {
        bind(target_label[static_cast<int>(i)]);
        bound_targets.insert(static_cast<int>(i));
      }
      const Instr& src = c->code[i];
      Instr in;
      in.op = src.op;
      in.aux = 0;
      in.cache = 0;
      in.cached = Value();
      in.cache_key = nullptr;
      in.ver[0] = in.ver[1] = 0;
      in.cache_ok = false;
      in.cached_bound = Value();
      in.bound_self = nullptr;
      in.arg = src.arg;
      if (src.op == RETURN_VALUE) {
        in.op = JUMP;
        in.arg = done;
      } else if (is_jump_op(src.op)) {
        in.arg = label_for(src.arg);
      } else if (src.op == LOAD_CONST) {
        in.arg = konst(c->consts[static_cast<std::size_t>(src.arg)]);
      } else if (src.op == LOAD_FAST || src.op == STORE_FAST || src.op == DELETE_FAST) {
        in.arg += offset;
      } else if (src.op == LOAD_GLOBAL || src.op == STORE_GLOBAL || src.op == DELETE_GLOBAL || src.op == LOAD_NAME ||
                 src.op == STORE_NAME || src.op == DELETE_NAME || src.op == LOAD_ATTR || src.op == STORE_ATTR ||
                 src.op == DELETE_ATTR) {
        in.arg = name_index(std::string(c->names[static_cast<std::size_t>(src.arg)]->view()));
      }
      if (d[i] >= 0) {
        u->depth = base_depth + d[i];
        if (u->depth > u->maxdepth) u->maxdepth = u->depth;
      }
      u->code->code.push_back(in);
      u->code->lines.push_back(c->lines[i]);
    }
    for (auto& kv : target_label)  // a target at the end of the callee body
      if (!bound_targets.count(kv.first)) bind(kv.second);
    bind(done);
    // Clear the inlined locals at once (the return value is on top of the stack): a callee frame would
    // release its arguments on return, and keeping them in the caller would delay finalization. A null
    // STORE_FAST, not DELETE_FAST, so a local the body never assigned (a loop variable over an empty
    // sequence) does not raise.
    for (int k = offset + static_cast<int>(c->varnames.size()) - 1; k >= offset; k--) {
      emit(LOAD_CONST, konst(Value()));
      emit(STORE_FAST, k);
    }
    return true;
  }
  void call(Node* n) {
    if (try_inline(n)) return;
    Node* f = n->a[0];
    // super() in a method: super(__class__, first argument)
    if (f->k == N_NAME && f->s == "super" && n->a.size() == 1 && u->sc->kind == SC_FUNCTION && resolve("super") == R_GLOBAL_IMPLICIT) {
      name_op("super", 0);
      if (u->cellidx.count("__class__") && !u->sc->params.empty()) {
        emit(LOAD_DEREF, u->cellidx["__class__"]);
        name_op(u->sc->params[0], 0);
        emit(CALL, 2);
      } else {
        emit(CALL, 0);
      }
      return;
    }
    expr(f);
    bool star = false, dstar = false;
    int npos = 0;
    std::vector<Node*> kws;
    for (std::size_t k = 1; k < n->a.size(); k++) {
      Node* x = n->a[k];
      if (x->k == N_STAR) star = true;
      if (x->k == N_KW) {
        kws.push_back(x);
        if (x->s.empty()) dstar = true;
      } else {
        npos++;
      }
    }
    if (!star && !dstar) {
      for (std::size_t k = 1; k < n->a.size(); k++)
        if (n->a[k]->k != N_KW) expr(n->a[k]);
      if (kws.empty()) {
        emit(CALL, npos);
        return;
      }
      std::vector<Value> names;
      for (Node* k : kws) {
        expr(k->a[0]);
        names.push_back(vobj(I->intern(k->s)));
      }
      Tuple* t = I->new_tuple();
      t->v = names;
      emit(LOAD_CONST, konst(vobj(t)));
      emit(CALL_KW, npos + static_cast<int>(kws.size()));
      return;
    }
    emit(BUILD_LIST, 0);
    for (std::size_t k = 1; k < n->a.size(); k++) {
      Node* x = n->a[k];
      if (x->k == N_KW) continue;
      if (x->k == N_STAR) {
        expr(x->a[0]);
        emit(LIST_EXTEND, 1);
      } else {
        expr(x);
        emit(LIST_APPEND, 1);
      }
    }
    emit(LIST_TO_TUPLE);
    if (!kws.empty()) {
      emit(BUILD_MAP, 0);
      for (Node* k : kws) {
        if (k->s.empty()) {
          expr(k->a[0]);
          emit(DICT_MERGE, 1);
        } else {
          emit(LOAD_CONST, kstr(k->s));
          expr(k->a[0]);
          emit(BUILD_MAP, 1);
          emit(DICT_MERGE, 1);
        }
      }
    }
    emit(CALL_EX, kws.empty() ? 0 : 1);
  }

  void comprehension(Node* n) {
    Scope* sc = SB.of[n];
    std::string name = sc->name;
    std::string qn = qualname_of(name);
    // the outermost iterable, evaluated here
    int flags = 0;
    if (!sc->freevars.empty()) {
      for (auto& fv : sc->freevars) closure_load(fv);
      emit(BUILD_TUPLE, static_cast<int>(sc->freevars.size()));
      flags |= 4;
    }
    Code* c = begin(sc, name, qn, n->line);
    c->argcount = 1;
    if (sc->generator) c->flags |= CO_GENERATOR;
    int kind = n->k;
    if (kind == N_LISTCOMP) emit(BUILD_LIST, 0);
    if (kind == N_SETCOMP) emit(BUILD_SET, 0);
    if (kind == N_DICTCOMP) emit(BUILD_MAP, 0);
    comp_loop(n, 0, kind);
    if (kind == N_GENEXP) load_none();
    emit(RETURN_VALUE);
    c = end();
    if (E.failed) return;
    emit(LOAD_CONST, konst(vobj(c)));
    emit(LOAD_CONST, kstr(qn));
    emit(MAKE_FUNCTION, flags);
    expr(n->body[0]->a[1]);
    emit(GET_ITER);
    emit(CALL, 1);
  }

  void comp_loop(Node* n, std::size_t k, int kind) {
    Node* f = n->body[k];
    int top = label(), done = label();
    if (k == 0) {
      emit(LOAD_FAST, u->varidx[".0"]);
    } else {
      expr(f->a[1]);
      emit(GET_ITER);
    }
    bind(top);
    emit(FOR_ITER, done);
    store(f->a[0]);
    for (std::size_t j = 2; j < f->a.size(); j++) cond_jump(f->a[j], false, top);
    if (k + 1 < n->body.size()) {
      comp_loop(n, k + 1, kind);
    } else {
      int depth = static_cast<int>(n->body.size()) + 1;
      switch (kind) {
        case N_LISTCOMP:
          expr(n->a[0]);
          emit(LIST_APPEND, depth);
          break;
        case N_SETCOMP:
          expr(n->a[0]);
          emit(SET_ADD, depth);
          break;
        case N_DICTCOMP:
          expr(n->a[0]);
          expr(n->a[1]);
          emit(MAP_ADD, depth);
          break;
        case N_GENEXP:
          expr(n->a[0]);
          emit(YIELD_VALUE, 0);
          emit(POP_TOP);
          break;
      }
    }
    emit(JUMP, top);
    bind(done);
  }
};

}  // namespace


// NFCAST_PY_DIS=1: the bytecode of every compiled code object on stderr (a debugging aid).
static const char* const kOpNames[] = {"NOP", "POP_TOP", "COPY", "SWAP", "LOAD_CONST", "LOAD_FAST", "STORE_FAST", "DELETE_FAST", "LOAD_DEREF", "STORE_DEREF", "DELETE_DEREF", "LOAD_CLOSURE", "LOAD_GLOBAL", "STORE_GLOBAL", "DELETE_GLOBAL", "LOAD_NAME", "STORE_NAME", "DELETE_NAME", "LOAD_CLASSDEREF", "BINARY_OP", "INPLACE_OP", "UNARY_NEG", "UNARY_POS", "UNARY_NOT", "UNARY_INVERT", "COMPARE_OP", "JUMP", "POP_JUMP_IF_FALSE", "POP_JUMP_IF_TRUE", "JUMP_IF_FALSE_OR_POP", "JUMP_IF_TRUE_OR_POP", "GET_ITER", "FOR_ITER", "BUILD_LIST", "BUILD_TUPLE", "BUILD_SET", "BUILD_MAP", "BUILD_SLICE", "BUILD_STRING", "LIST_APPEND", "SET_ADD", "MAP_ADD", "LIST_EXTEND", "SET_UPDATE", "DICT_UPDATE", "DICT_MERGE", "LIST_TO_TUPLE", "FORMAT_VALUE", "UNPACK_SEQUENCE", "UNPACK_EX", "BINARY_SUBSCR", "STORE_SUBSCR", "DELETE_SUBSCR", "LOAD_ATTR", "STORE_ATTR", "DELETE_ATTR", "CALL", "CALL_KW", "CALL_EX", "MAKE_FUNCTION", "MAKE_CLASS", "RETURN_VALUE", "YIELD_VALUE", "GET_YIELD_FROM_ITER", "SEND", "RAISE_VARARGS", "RERAISE", "PUSH_EXC_INFO", "POP_EXCEPT", "CHECK_EXC_MATCH", "TYPE_OF", "IMPORT_NAME", "IMPORT_STAR", "LOAD_LOCALS", "EXIT_SUPPRESS"};

static void disassemble(StateImpl* I, Code* c) {
  std::string out = "code " + c->qualname->s + ":\n";
  char b[256];
  for (std::size_t k = 0; k < c->code.size(); k++) {
    const Instr& in = c->code[k];
    snprintf(b, sizeof b, "  %4zu %4d %-20s %d\n", k, static_cast<int>(c->lines[k]), in.op < NUM_OPS ? kOpNames[in.op] : "?",
             static_cast<int>(in.arg));
    out += b;
  }
  for (const ExcEntry& e : c->excs) {
    snprintf(b, sizeof b, "  exc [%d, %d) -> %d depth %d\n", static_cast<int>(e.start), static_cast<int>(e.end),
             static_cast<int>(e.handler), static_cast<int>(e.depth));
    out += b;
  }
  I->S->err(out);
  for (Value& v : c->consts)
    if (is_kind(v, K_CODE)) disassemble(I, static_cast<Code*>(v.o));
}

Code* StateImpl::compile(std::string_view src, std::string_view filename, int mode, std::string& err, int& err_line) {
  Err E;
  Lexer L(src, E);
  if (!L.run()) {
    err = E.msg;
    err_line = E.line;
    return nullptr;
  }
  Parser P(L.toks, E);
  std::vector<Node*> stmts;
  Node* ex = nullptr;
  if (mode == M_EVAL) {
    while (P.cur().t == TK_NEWLINE) P.i++;
    ex = P.testlist_star();
    while (P.cur().t == TK_NEWLINE) P.i++;
    if (!E.failed && P.cur().t != TK_END) P.fail("invalid syntax");
  } else {
    stmts = P.file();
  }
  if (E.failed) {
    err = E.msg;
    err_line = E.line;
    return nullptr;
  }
  ScopeBuilder SB(E);
  Scope top;
  top.kind = SC_MODULE;
  top.node = nullptr;
  top.parent = nullptr;
  top.name = "<module>";
  if (mode == M_EVAL)
    SB.expr(&top, ex);
  else
    SB.stmts(&top, stmts);
  if (!E.failed) SB.analyze(&top, {});
  if (E.failed) {
    err = E.msg;
    err_line = E.line;
    return nullptr;
  }
  Compiler C(this, E, SB, filename);
  if (mode != M_EVAL) {  // a name rebound at module level (re-def, lambda assignment, import, del)
    std::set<std::string> defs, bound;  // cannot be inlined: a later binding would call a different body
    std::map<std::string, int> def_count;
    for (Node* s : stmts) {
      if (s->k == S_DEF) { defs.insert(s->s); if (++def_count[s->s] > 1) C.inline_poison.insert(s->s); }
      auto bind_name = [&](Node* t) {
        if (t && t->k == N_NAME) bound.insert(t->s);
      };
      if (s->k == S_ASSIGN) {
        for (std::size_t k = 0; k + 1 < s->a.size(); k++) bind_name(s->a[k]);
      } else if (s->k == S_ANN) {
        bind_name(s->a[0]);
      } else if (s->k == S_DEL) {
        for (Node* t : s->a) bind_name(t);
      }
    }
    for (const auto& nm : defs)
      if (bound.count(nm)) C.inline_poison.insert(nm);
  }
  // The code objects are reachable from no root until the module function exists: no collection runs during a compile
  // (collections run only at the evaluator's safe points).
  C.begin(&top, "<module>", "<module>", 1);
  if (mode == M_EVAL) {
    C.expr(ex);
    C.emit(RETURN_VALUE);
  } else {
    C.body(stmts);
    C.load_none();
    C.emit(RETURN_VALUE);
  }
  Code* c = C.end();
  if (E.failed) {
    err = E.msg;
    err_line = E.line;
    return nullptr;
  }
  const char* dis = getenv("NFCAST_PY_DIS");
  if (dis && *dis == '1' && filename != "<prelude>") disassemble(this, c);
  return c;
}

}  // namespace py
}  // namespace nfcast
