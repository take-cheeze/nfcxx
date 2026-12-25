// Lexer and parser of the Nix language. The tokens follow Nix's flex rules (the longest match wins, so a/b is a path and x:y a
// URI), and indented strings are split into the same pieces, since stripping looks at each piece.
#include <algorithm>
#include <array>
#include <charconv>
#include <deque>

#include "nfcast_nix_impl.hpp"

namespace nfcast::nix {

namespace {
enum Tok : int { tkEof = 256, tkId, tkInt, tkFloat, tkPath, tkHPath, tkSPath, tkUri, tkStr, tkInd, tkEq, tkNeq, tkLe, tkGe, tkAnd, tkOr, tkImpl, tkUpdate,
                 tkConcat, tkEllipsis, tkInterp, tkIf, tkThen, tkElse, tkAssert, tkWith, tkLet, tkIn, tkRec, tkInherit, tkOrKw, tkPipeR, tkPipeL };
struct Token {
  int t = tkEof;
  uint32_t p = 0, end = 0;
  std::string_view s;   // in the source
  bool interp = false;   // a path followed by ${
};
// what a byte can be in, from a table: the lexer asks a few times for each byte of a file
enum : uint8_t { inAlpha = 1, inDigit = 2, inPath = 4, inId = 8, inUri = 16, inScheme = 32 };
constexpr std::array<uint8_t, 256> classes = [] {
  std::array<uint8_t, 256> r{};
  auto add = [&](std::string_view l, uint8_t k) {
    for (char c : l) r[(unsigned char)c] |= k;
  };
  for (int i = 0; i < 26; i++) r[(size_t)('a' + i)] = r[(size_t)('A' + i)] = inAlpha | inPath | inId | inUri | inScheme;
  for (int i = 0; i < 10; i++) r[(size_t)('0' + i)] = inDigit | inPath | inId | inUri | inScheme;
  add("._-+", inPath), add("_'-", inId), add("%/?:@&=+$,-_.!~*'", inUri), add("+-.", inScheme);
  return r;
}();
bool is(char c, uint8_t k) { return classes[(unsigned char)c] & k; }
bool pathCh(char c) { return is(c, inPath); }
bool idCh(char c) { return is(c, inId); }
Str home() {
  const char *h = getenv("HOME");
  return h ? h : "";
}

int keyword(std::string_view s) {
  if (s.size() < 2 || s.size() > 7) return tkId;
  switch (s[0]) {
    case 'a': return s == "assert" ? tkAssert : tkId;
    case 'e': return s == "else" ? tkElse : tkId;
    case 'i': return s == "in" ? tkIn : s == "if" ? tkIf : s == "inherit" ? tkInherit : tkId;
    case 'l': return s == "let" ? tkLet : tkId;
    case 'o': return s == "or" ? tkOrKw : tkId;
    case 'r': return s == "rec" ? tkRec : tkId;
    case 't': return s == "then" ? tkThen : tkId;
    case 'w': return s == "with" ? tkWith : tkId;
    default: return tkId;
  }
}

struct Parser {
  const Str &s;
  Str file, dir;
  uint32_t base;
  size_t p = 0;
  Token tok;
  std::deque<Token> ahead;

  Pos at(size_t off) const { return base + (Pos)off; }
  // the settings lint-WHAT-literals: "ignore", "warn" or "fatal"
  void lint(const char *setting, const Str &m, size_t off) {
    const Str how = interp->host.text(setting), text = m + " (" + setting + ")";
    if (size_t n = text.find("discouraged"); how == "fatal" && n != Str::npos) fail(text.substr(0, n) + "disallowed" + text.substr(n + 11), off);
    if (how == "fatal") fail(text, off);
    if (how == "warn") interp->host.log("warning: " + text + "\n       at " + posStr(at(off)));
  }
  [[noreturn]] void fail(const Str &m, size_t off) { throw EvalError(m, at(off)); }
  [[noreturn]] void unexpected(const Str &want = "") {
    Str got = tok.t == tkEof ? "end of file" : "'" + s.substr(tok.p, std::min<size_t>(tok.end - tok.p, 40)) + "'";
    fail("syntax error, unexpected " + got + (want.empty() ? "" : ", expecting " + want), tok.p);
  }
  char ch(size_t i) const { return i < s.size() ? s[i] : '\0'; }

  Token lex() {
    for (;;) {
      char c = ch(p);
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p++;
      else if (c == '#') {
        while (p < s.size() && s[p] != '\n' && s[p] != '\r') p++;
      } else if (c == '/' && ch(p + 1) == '*') {
        size_t e = s.find("*/", p + 2);
        if (e == Str::npos) fail("unterminated comment", p);
        p = e + 2;
      } else break;
    }
    Token t;
    t.p = (uint32_t)p;
    if (p >= s.size()) {
      t.end = t.p;
      return t;
    }
    size_t idEnd = p, uriEnd = p, pathEnd = p, numEnd = p;
    bool isFloat = false, trailing = false, interp = false;
    char c = s[p];
    if (is(c, inAlpha) || c == '_')
      while (idCh(ch(idEnd))) idEnd++;
    if (is(c, inAlpha)) {
      size_t i = p + 1;
      while (is(ch(i), inScheme)) i++;
      if (ch(i) == ':') {
        size_t j = i + 1;
        while (is(ch(j), inUri)) j++;
        if (j > i + 1) uriEnd = j;
      }
    }
    if (is(c, inDigit) || (c == '.' && is(ch(p + 1), inDigit))) {
      size_t i = p;
      while (is(ch(i), inDigit)) i++;
      numEnd = i;
      bool lead = c != '0' && c != '.';   // [1-9][0-9]*\.[0-9]*  or  0?\.[0-9]+
      if (ch(i) == '.' && (lead || (i - p <= 1 && is(ch(i + 1), inDigit)))) {
        i++;
        while (is(ch(i), inDigit)) i++;
        isFloat = true;
        numEnd = i;
        if (ch(i) == 'e' || ch(i) == 'E') {
          size_t j = i + 1;
          if (ch(j) == '+' || ch(j) == '-') j++;
          if (is(ch(j), inDigit)) {
            while (is(ch(j), inDigit)) j++;
            numEnd = j;
          }
        }
      }
    }
    {   // paths
      size_t i = p;
      bool home = c == '~', have = false;
      if (home) i++;
      else
        while (pathCh(ch(i))) i++;
      while (ch(i) == '/') {
        size_t j = i + 1;
        while (pathCh(ch(j))) j++;
        if (j > i + 1) {
          i = j, have = true;
          continue;
        }
        if (ch(j) == '$' && ch(j + 1) == '{') i = j, have = interp = true;
        else if (have) i = j, trailing = true;
        break;
      }
      if (have) {
        pathEnd = i;
        if (ch(i) == '$' && ch(i + 1) == '{') interp = true;
      }
    }
    size_t best = std::max({idEnd, uriEnd, pathEnd, numEnd});
    auto fin = [&](int k, size_t e) {
      t.t = k, t.end = (uint32_t)e, t.s = std::string_view(s).substr(p, e - p), p = e;
      return t;
    };
    if (best > p) {
      if (pathEnd == best) {
        if (trailing && !interp) fail("path has a trailing slash", p);
        t.interp = interp;
        return fin(c == '~' ? tkHPath : tkPath, best);
      }
      if (uriEnd == best) return fin(tkUri, best);
      if (idEnd == best) {
        fin(tkId, best);
        t.t = keyword(t.s);
        return t;
      }
      return fin(isFloat ? tkFloat : tkInt, best);
    }
    if (c == '<') {
      size_t i = p + 1;
      while (pathCh(ch(i))) {
        while (pathCh(ch(i))) i++;
        if (ch(i) == '/' && pathCh(ch(i + 1))) i++;
        else break;
      }
      if (i > p + 1 && ch(i) == '>') return fin(tkSPath, i + 1);
    }
    if (c == '"') return fin(tkStr, p + 1);
    if (c == '\'' && ch(p + 1) == '\'') {
      size_t i = p + 2, j = i;
      while (ch(j) == ' ') j++;
      return fin(tkInd, ch(j) == '\n' ? j + 1 : i);
    }
    auto two = [](char x, char y) { return (unsigned char)x << 8 | (unsigned char)y; };
    switch (two(c, ch(p + 1))) {
      case '.' << 8 | '.': if (ch(p + 2) == '.') return fin(tkEllipsis, p + 3); break;
      case '=' << 8 | '=': return fin(tkEq, p + 2);
      case '!' << 8 | '=': return fin(tkNeq, p + 2);
      case '<' << 8 | '=': return fin(tkLe, p + 2);
      case '>' << 8 | '=': return fin(tkGe, p + 2);
      case '&' << 8 | '&': return fin(tkAnd, p + 2);
      case '|' << 8 | '|': return fin(tkOr, p + 2);
      case '-' << 8 | '>': return fin(tkImpl, p + 2);
      case '/' << 8 | '/': return fin(tkUpdate, p + 2);
      case '+' << 8 | '+': return fin(tkConcat, p + 2);
      case '$' << 8 | '{': return fin(tkInterp, p + 2);
      case '|' << 8 | '>': return fin(tkPipeR, p + 2);
      case '<' << 8 | '|': return fin(tkPipeL, p + 2);
      default: break;
    }
    return fin((unsigned char)c, p + 1);
  }
  void next() {
    if (ahead.empty()) tok = lex();
    else tok = ahead.front(), ahead.pop_front();
  }
  const Token &peek(size_t n) {   // n >= 1
    while (ahead.size() < n) ahead.push_back(lex());
    return ahead[n - 1];
  }
  void expect(int t, const char *what) {
    if (tok.t != t) unexpected(what);
    next();
  }
  template <class T> T *mk(size_t off) {
    T *e = new T;
    e->pos = at(off);
    return e;
  }
  Expr *str(const Str &v, size_t off) {
    auto *e = mk<ExprConst>(off);
    e->v.mkStr(v);
    return e;
  }

  // after "${": the expression; the lexer is left just after "}"
  Expr *interpolated() {
    next();
    Expr *e = expr();
    if (tok.t != '}') unexpected("'}'");
    return e;
  }
  // tok is the opening quote; ends with tok after the string
  Expr *string() {
    size_t start = tok.p;
    std::vector<Expr *> parts;
    Str cur;
    size_t curAt = p;
    auto flush = [&] {
      if (!cur.empty()) parts.push_back(str(cur, curAt)), cur.clear();
    };
    bool any = false;
    for (;;) {
      if (p >= s.size()) fail("unterminated string", start);
      char c = s[p];
      if (c == '"') break;
      if (c == '$' && ch(p + 1) == '{') {
        flush();
        p += 2;
        parts.push_back(interpolated());
        any = true;
        curAt = p;
      } else if (c == '\\') {
        char d = ch(p + 1);
        cur += d == 'n' ? '\n' : d == 'r' ? '\r' : d == 't' ? '\t' : d;
        p += 2;
      } else if (c == '$' && ch(p + 1) != '"' && ch(p + 1) != '\\') {
        cur += c, cur += ch(p + 1);   // "$$" is taken whole: "$${x}" has no interpolation
        p += 2;
      } else if (c == '\r') {
        cur += '\n';
        p += ch(p + 1) == '\n' ? 2 : 1;
      } else cur += c, p++;
    }
    flush();
    p++;
    next();
    if (!any) {
      if (parts.empty()) return str("", start);
      return parts[0];
    }
    auto *e = mk<ExprInterp>(start);
    e->string = true;
    e->e = parts;
    return e;
  }
  struct Piece {
    Expr *e = nullptr;
    Str s;
    bool ind = false;
    size_t off = 0;
  };
  Expr *indString() {
    size_t start = tok.p;
    std::vector<Piece> ps;
    auto add = [&](Str x, bool ind, size_t off) { ps.push_back({nullptr, std::move(x), ind, off}); };
    for (;;) {
      if (p >= s.size()) fail("unterminated indented string", start);
      size_t o = p;
      // ([^$'] | $[^{'] | '[^'$])+
      Str run;
      for (;;) {
        char c = ch(p);
        if (p >= s.size()) break;
        if (c != '$' && c != '\'') run += c, p++;
        else if (p + 1 < s.size() && (c == '$' ? s[p + 1] != '{' && s[p + 1] != '\'' : s[p + 1] != '\'' && s[p + 1] != '$')) run += c, run += s[p + 1], p += 2;
        else break;
      }
      if (!run.empty()) {
        add(run, true, o);
        continue;
      }
      char c = ch(p);
      if (c == '$' && ch(p + 1) == '{') {
        p += 2;
        ps.push_back({interpolated(), "", false, o});
      } else if (c == '$') add("$", false, o), p++;
      else if (ch(p + 1) == '\'') {
        if (ch(p + 2) == '$') add("$", false, o), p += 3;
        else if (ch(p + 2) == '\'') add("''", false, o), p += 3;
        else if (ch(p + 2) == '\\') {
          char d = ch(p + 3);
          add(Str(1, d == 'n' ? '\n' : d == 'r' ? '\r' : d == 't' ? '\t' : d), false, o), p += 4;
        } else {
          p += 2;
          break;
        }
      } else add("'", false, o), p++;
    }
    next();
    return strip(ps, start);
  }
  Expr *strip(std::vector<Piece> &ps, size_t start) {
    if (ps.empty()) return str("", start);
    bool sol = true;
    size_t minInd = 1000000, cur = 0;
    for (auto &x : ps) {
      if (x.e || !x.ind) {
        if (sol) sol = false, minInd = std::min(minInd, cur);
        continue;
      }
      for (char c : x.s) {
        if (sol) {
          if (c == ' ') cur++;
          else if (c == '\n') cur = 0;
          else sol = false, minInd = std::min(minInd, cur);
        } else if (c == '\n') sol = true, cur = 0;
      }
    }
    std::vector<Expr *> out;
    sol = true;
    size_t dropped = 0;
    bool any = false;
    Str acc;
    size_t accAt = start;
    auto flush = [&] {
      if (!acc.empty()) out.push_back(str(acc, accAt)), acc.clear();
    };
    for (size_t k = 0; k < ps.size(); k++) {
      auto &x = ps[k];
      if (x.e) {
        flush();
        sol = false, dropped = 0, any = true;
        out.push_back(x.e);
        continue;
      }
      Str r;
      for (char c : x.s) {
        if (sol) {
          if (c == ' ') {
            if (dropped++ >= minInd) r += c;
          } else if (c == '\n') dropped = 0, r += c;
          else sol = false, dropped = 0, r += c;
        } else {
          r += c;
          if (c == '\n') sol = true;
        }
      }
      if (k + 1 == ps.size()) {   // the last line goes when it holds spaces only
        size_t q = r.find_last_of('\n');
        if (q != Str::npos && r.find_first_not_of(' ', q + 1) == Str::npos) r.resize(q + 1);
      }
      if (acc.empty()) accAt = x.off;
      acc += r;
    }
    flush();
    if (!any) return out.empty() ? str("", start) : out[0];
    auto *e = mk<ExprInterp>(start);
    e->string = true;
    e->e = out;
    return e;
  }
  Expr *path() {
    const Token t = tok;
    Str x(t.s);
    if (t.t == tkHPath && interp->host.on("pure-eval")) fail("the path '" + x + "' can not be resolved in pure mode", t.p);
    if (t.t != tkHPath && x[0] == '/')
      lint("lint-absolute-path-literals", "absolute path literals are not portable. Consider replacing path literal '" + x + "' by a string, relative path, or parameter", t.p);
    else if (t.t != tkHPath && x[0] != '.')
      lint("lint-short-path-literals", "relative path literal '" + x + "' should be prefixed with '.' for clarity: './" + x + "'", t.p);
    const bool slash = x.back() == '/';
    x = t.t == tkHPath ? home() + x.substr(1) : x[0] == '/' ? x : dir + "/" + x;
    Str lit = canonPath(x);
    if (slash && lit != "/") lit += "/";
    auto *c = mk<ExprConst>(t.p);
    c->v.mkPath(lit);
    if (!t.interp) {
      next();
      return c;
    }
    auto *e = mk<ExprInterp>(t.p);
    e->e.push_back(c);
    while (ch(p) == '$' && ch(p + 1) == '{') {
      p += 2;
      e->e.push_back(interpolated());
      size_t b = p;
      while (pathCh(ch(p)) || (ch(p) == '/' && (pathCh(ch(p + 1)) || (ch(p + 1) == '$' && ch(p + 2) == '{')))) p++;
      if (p > b) e->e.push_back(str(s.substr(b, p - b), b));
    }
    next();
    return e;
  }

  // --- attribute sets ---
  AttrName attrName() {
    AttrName n;
    if (tok.t == tkId || tok.t == tkOrKw) n.sym = intern(tok.s), next();
    else if (tok.t == tkStr) {
      Expr *e = string();
      if (auto *c = dynamic_cast<ExprConst *>(e)) n.sym = intern(c->v.sv());
      else n.e = e;
    } else if (tok.t == tkInterp) {
      Expr *e = interpolated();
      next();
      if (auto *c = dynamic_cast<ExprConst *>(e); c && c->v.tag() == tString) n.sym = intern(c->v.sv());
      else n.e = e;
    } else unexpected("an attribute name");
    return n;
  }
  std::vector<AttrName> attrPath() {
    std::vector<AttrName> r{attrName()};
    while (tok.t == '.') next(), r.push_back(attrName());
    return r;
  }
  [[noreturn]] void dup(Sym n, Pos p2, Pos prev) {
    throw EvalError("attribute '" + symName(n) + "' already defined at " + posStr(prev), p2);
  }
  void mergeInto(ExprAttrs *to, ExprAttrs *from) {
    uint32_t shift = (uint32_t)to->froms.size();
    for (auto *f : from->fromVars) f->idx += shift, to->fromVars.push_back(f);
    to->froms.insert(to->froms.end(), from->froms.begin(), from->froms.end());
    for (auto &[k, d] : from->attrs) {
      auto it = to->attrs.find(k);
      if (it != to->attrs.end()) dup(k, d.pos, it->second.pos);
      to->attrs.emplace(k, d);
    }
    to->dyn.insert(to->dyn.end(), from->dyn.begin(), from->dyn.end());
  }
  void addAttr(ExprAttrs *a, std::vector<AttrName> &path, Expr *e, Pos pos) {
    for (size_t i = 0; i + 1 < path.size(); i++) {
      ExprAttrs *in;
      if (path[i].sym) {
        auto it = a->attrs.find(path[i].sym);
        if (it != a->attrs.end()) {
          in = it->second.kind == ExprAttrs::Plain ? dynamic_cast<ExprAttrs *>(it->second.e) : nullptr;
          if (!in) dup(path[i].sym, pos, it->second.pos);
        } else {
          in = new ExprAttrs;
          in->pos = pos;
          a->attrs[path[i].sym] = {in, pos, ExprAttrs::Plain};
        }
      } else {
        in = new ExprAttrs;
        in->pos = pos;
        a->dyn.push_back({path[i].e, in, pos});
      }
      a = in;
    }
    AttrName &l = path.back();
    if (!l.sym) {
      a->dyn.push_back({l.e, e, pos});
      return;
    }
    auto it = a->attrs.find(l.sym);
    if (it != a->attrs.end()) {
      auto *x = it->second.kind == ExprAttrs::Plain ? dynamic_cast<ExprAttrs *>(it->second.e) : nullptr;
      auto *y = dynamic_cast<ExprAttrs *>(e);
      if (!x || !y) dup(l.sym, pos, it->second.pos);
      mergeInto(x, y);
      return;
    }
    if (auto *f = dynamic_cast<ExprLambda *>(e)) f->name = l.sym;
    a->attrs[l.sym] = {e, pos, ExprAttrs::Plain};
  }
  void binds(ExprAttrs *a, int end) {
    while (tok.t != end) {
      size_t o = tok.p;
      if (tok.t == tkInherit) {
        next();
        Expr *from = nullptr;
        uint32_t idx = 0;
        if (tok.t == '(') {
          next();
          from = expr();
          expect(')', "')'");
          idx = (uint32_t)a->froms.size();
          a->froms.push_back(from);
        }
        while (tok.t != ';') {
          size_t q = tok.p;
          AttrName n = attrName();
          if (!n.sym) fail("dynamic attributes not allowed in inherit", q);
          auto it = a->attrs.find(n.sym);
          if (it != a->attrs.end()) dup(n.sym, at(q), it->second.pos);
          if (from) {
            auto *f = mk<ExprFrom>(q);
            f->idx = idx;
            a->fromVars.push_back(f);
            auto *sel = mk<ExprSelect>(q);
            sel->e = f;
            sel->path.push_back(n);
            a->attrs[n.sym] = {sel, at(q), ExprAttrs::From};
          } else {
            auto *v = mk<ExprVar>(q);
            v->name = n.sym;
            a->attrs[n.sym] = {v, at(q), ExprAttrs::Inherited};
          }
        }
        next();
      } else {
        auto path = attrPath();
        expect('=', "'.' or '='");
        Expr *e = expr();
        if (tok.t != ';') unexpected("';'");
        next();
        addAttr(a, path, e, at(o));
      }
    }
  }

  // --- expressions ---
  Expr *simple() {
    size_t o = tok.p;
    checkStack(interp, at(o));
    switch (tok.t) {
      case tkId: {
        if (tok.s == "__curPos") {
          next();
          return mk<ExprCurPos>(o);
        }
        auto *v = mk<ExprVar>(o);
        v->name = intern(tok.s);
        next();
        return v;
      }
      case tkInt: {
        auto *c = mk<ExprConst>(o);
        int64_t i;
        auto r = std::from_chars(tok.s.data(), tok.s.data() + tok.s.size(), i);
        if (r.ec != std::errc()) fail("invalid integer '" + Str(tok.s) + "'", o);
        c->v.mkInt(i);
        next();
        return c;
      }
      case tkFloat: {
        auto *c = mk<ExprConst>(o);
        c->v.mkFloat(strtod(Str(tok.s).c_str(), nullptr));
        next();
        return c;
      }
      case tkUri: {
        lint("lint-url-literals", "URL literals are discouraged. Consider using a string literal \"" + Str(tok.s) + "\" instead", tok.p);
        Expr *e = str(Str(tok.s), o);
        next();
        return e;
      }
      case tkStr: return string();
      case tkInd: return indString();
      case tkPath:
      case tkHPath: return path();
      case tkSPath: {
        auto *c = mk<ExprCall>(o);
        auto *f = mk<ExprVar>(o), *n = mk<ExprVar>(o);
        f->name = intern("__findFile"), n->name = intern("__nixPath");
        c->f = f;
        c->args = {n, str(Str(tok.s.substr(1, tok.s.size() - 2)), o)};
        next();
        return c;
      }
      case '(': {
        next();
        Expr *e = expr();
        expect(')', "')'");
        return e;
      }
      case '[': {
        next();
        auto *l = mk<ExprList>(o);
        while (tok.t != ']') l->e.push_back(select());
        next();
        return l;
      }
      case tkRec:
      case '{': {
        auto *a = mk<ExprAttrs>(o);
        if (tok.t == tkRec) a->rec = true, next();
        expect('{', "'{'");
        binds(a, '}');
        next();
        return a;
      }
      case tkLet: {   // let { ...; body = e; }
        next();
        auto *a = mk<ExprAttrs>(o);
        a->rec = true;
        expect('{', "'{'");
        binds(a, '}');
        next();
        auto *x = mk<ExprSelect>(o);
        x->e = a;
        x->path.push_back({intern("body"), nullptr});
        return x;
      }
      default: unexpected();
    }
  }
  Expr *select() {
    size_t o = tok.p;
    Expr *e = simple();
    if (tok.t == '.') {
      auto *x = mk<ExprSelect>(o);
      next();
      x->pos = at(tok.p);
      x->e = e;
      x->path = attrPath();
      if (tok.t == tkOrKw) next(), x->def = select();
      return x;
    }
    if (tok.t == tkOrKw) {   // "f or": an old way to pass a variable named "or"
      auto *c = mk<ExprCall>(o);
      auto *v = mk<ExprVar>(tok.p);
      v->name = intern("or");
      c->f = e;
      c->args.push_back(v);
      next();
      return c;
    }
    return e;
  }
  bool startsSimple() const {
    switch (tok.t) {
      case tkId: case tkInt: case tkFloat: case tkUri: case tkStr: case tkInd: case tkPath: case tkHPath: case tkSPath: case '(': case '[': case tkRec: case '{': return true;
      case tkLet: return true;
      default: return false;
    }
  }
  Expr *app() {
    size_t o = tok.p;
    Expr *f = select();
    if (!startsSimple()) return f;
    auto *c = mk<ExprCall>(o);
    c->f = f;
    while (startsSimple()) c->args.push_back(select());
    return c;
  }
  ExprOp *bin(Op op, Expr *a, Expr *b, size_t o) {
    auto *e = mk<ExprOp>(o);
    e->op = op, e->a = a, e->b = b;
    return e;
  }
  // levels, loosest first: 0 pipes, 1 ->, 2 ||, 3 &&, 4 == !=, 5 < >, 6 //, 7 !, 8 + -, 9 * /, 10 ++, 11 ?, 12 unary -
  Expr *op(int min) {
    size_t o = tok.p;
    checkStack(interp, at(o));
    Expr *l;
    if (tok.t == '!') next(), l = bin(oNot, op(8), nullptr, o);
    else if (tok.t == '-') next(), l = bin(oNeg, op(13), nullptr, o);
    else l = app();
    for (;;) {
      size_t q = tok.p;
      int t = tok.t;
      auto level = [&](int lv, Op k, int right) {
        if (lv < min) return false;
        next();
        l = bin(k, l, op(right), q);
        return true;
      };
      auto nonassoc = [&](int lv, Op k) {
        if (lv < min) return false;
        next();
        l = bin(k, l, op(lv + 1), q);
        bool again = lv == 4 ? tok.t == tkEq || tok.t == tkNeq : tok.t == '<' || tok.t == '>' || tok.t == tkLe || tok.t == tkGe;
        if (again) unexpected();
        return true;
      };
      bool more = false;
      switch (t) {
        case tkPipeR:
          if (min > 0) return l;
          next();
          {
            auto *c = mk<ExprCall>(q);
            c->f = op(1), c->args.push_back(l), l = c;
          }
          more = true;
          break;
        case tkPipeL:
          if (min > 0) return l;
          next();
          {
            auto *c = mk<ExprCall>(q);
            c->f = l, c->args.push_back(op(0)), l = c;
          }
          more = true;
          break;
        case tkImpl: more = level(1, oImpl, 1); break;
        case tkOr: more = level(2, oOr, 3); break;
        case tkAnd: more = level(3, oAnd, 4); break;
        case tkEq: more = nonassoc(4, oEq); break;
        case tkNeq: more = nonassoc(4, oNeq); break;
        case '<': more = nonassoc(5, oLt); break;
        case '>': more = nonassoc(5, oGt); break;
        case tkLe: more = nonassoc(5, oLe); break;
        case tkGe: more = nonassoc(5, oGe); break;
        case tkUpdate: more = level(6, oUpdate, 6); break;
        case '+':
          if (8 < min) return l;
          next();
          {
            Expr *r = op(9);
            auto *i = mk<ExprInterp>(q);
            i->e = {l, r};
            l = i;
          }
          more = true;
          break;
        case '-': more = level(8, oSub, 9); break;
        case '*': more = level(9, oMul, 10); break;
        case '/': more = level(9, oDiv, 10); break;
        case tkConcat: more = level(10, oConcat, 10); break;
        case '?':
          if (11 < min) return l;
          next();
          {
            auto *h = mk<ExprHasAttr>(q);
            h->e = l;
            h->path = attrPath();
            l = h;
          }
          more = true;
          break;
        default: return l;
      }
      if (!more) return l;
    }
  }
  void formals(ExprLambda *f) {   // tok is '{'
    f->hasFormals = true;
    next();
    while (tok.t != '}') {
      if (tok.t == tkEllipsis) {
        f->ellipsis = true;
        next();
        if (tok.t != '}') unexpected("'}'");
        break;
      }
      if (tok.t != tkId && tok.t != tkOrKw) unexpected("a formal argument");
      Formal x{intern(tok.s), at(tok.p), nullptr};
      next();
      if (tok.t == '?') next(), x.def = expr();
      f->formals.push_back(x);
      if (tok.t == ',') next();
      else if (tok.t != '}') unexpected("',' or '}'");
    }
    next();
    std::stable_sort(f->formals.begin(), f->formals.end(), [](auto &a, auto &b) { return a.name < b.name; });
    for (size_t i = 1; i < f->formals.size(); i++)
      if (f->formals[i].name == f->formals[i - 1].name)
        throw EvalError("duplicate formal function argument '" + symName(f->formals[i].name) + "'", f->formals[i].pos);
  }
  bool atFormals() {
    int a = peek(1).t;
    if (a == tkEllipsis) return true;
    if (a == '}') return peek(2).t == ':' || peek(2).t == '@';
    if (a != tkId && a != tkOrKw) return false;
    int b = peek(2).t;
    if (b == ',' || b == '?') return true;
    return b == '}' && (peek(3).t == ':' || peek(3).t == '@');
  }
  Expr *expr() {
    size_t o = tok.p;
    checkStack(interp, at(o));
    switch (tok.t) {
      case tkId:
        if (peekColon()) {
          auto *f = mk<ExprLambda>(o);
          f->arg = intern(tok.s);
          next();
          if (tok.t == '@') {
            next();
            if (tok.t != '{') unexpected("'{'");
            formals(f);
          }
          return body(f);
        }
        break;
      case '{':
        if (atFormals()) {
          auto *f = mk<ExprLambda>(o);
          formals(f);
          if (tok.t == '@') {
            next();
            if (tok.t != tkId) unexpected("an identifier");
            f->arg = intern(tok.s);
            next();
          }
          return body(f);
        }
        break;
      case tkAssert: {
        next();
        auto *a = mk<ExprAssert>(o);
        size_t b = tok.p;
        a->c = expr();
        a->text = trim(s.substr(b, tok.p - b));
        expect(';', "';'");
        a->body = expr();
        return a;
      }
      case tkWith: {
        next();
        auto *w = mk<ExprWith>(o);
        w->attrs = expr();
        expect(';', "';'");
        w->body = expr();
        return w;
      }
      case tkLet: {
        if (peek(1).t == '{') break;
        next();
        auto *l = mk<ExprLet>(o);
        l->attrs = mk<ExprAttrs>(o);
        l->attrs->rec = true;
        binds(l->attrs, tkIn);
        if (!l->attrs->dyn.empty()) throw EvalError("dynamic attributes not allowed in let", l->attrs->dyn[0].pos);
        next();
        l->body = expr();
        return l;
      }
      case tkIf: {
        next();
        auto *i = mk<ExprIf>(o);
        i->c = expr();
        expect(tkThen, "'then'");
        i->t = expr();
        expect(tkElse, "'else'");
        i->f = expr();
        return i;
      }
    }
    return op(0);
  }
  bool peekColon() {   // only looks past an identifier when that cannot run into a string
    if (!ahead.empty()) return ahead[0].t == ':' || ahead[0].t == '@';
    size_t save = p;
    Token t = lex();
    p = save;
    return t.t == ':' || t.t == '@';
  }
  Expr *body(ExprLambda *f) {
    if (f->arg)
      for (auto &x : f->formals)
        if (x.name == f->arg) throw EvalError("duplicate formal function argument '" + symName(f->arg) + "'", x.pos);
    expect(':', "':'");
    f->body = expr();
    return f;
  }
};
}  // namespace

Expr *parseNix(const Str &text, const Str &file, const Str &dir, StaticEnv *senv) {
  if (text.find('\0') != Str::npos) throw EvalError("input" + (file.empty() ? Str() : " '" + file + "'") + " contains a null byte");
  interp->sources.push_back({file, text, interp->nextBase});
  uint32_t base = interp->nextBase;
  interp->nextBase += (uint32_t)text.size() + 2;
  Permanent code;
  Parser p{text, file, dir, base, 0, {}, {}};
  p.next();
  Expr *e = p.expr();
  if (p.tok.t != tkEof) p.unexpected("end of file");
  e->bind(senv);
  return e;
}

// a line of "nix repl": an expression, or bindings "a = 1; b = 2", with or without the last semicolon, as a set (BINDS). Nothing when TEXT is
// the beginning of one.
Expr *parseLine(const Str &text, const Str &dir, StaticEnv *senv, bool &binds) {
  interp->sources.push_back({"", text, interp->nextBase});
  uint32_t base = interp->nextBase;
  interp->nextBase += (uint32_t)text.size() + 2;
  Permanent code;
  std::optional<EvalError> first;
  for (int kind = 0; kind < 3; kind++) {
    const Str t = kind == 1 ? text + "\n;" : text;
    Parser p{t, "", dir, base, 0, {}, {}};
    Expr *e = nullptr;
    try {
      p.next();
      if (!kind && p.tok.t == tkEof) kind = 1;   // a comment
      if (!kind) {
        e = p.expr();
        if (p.tok.t != tkEof) p.unexpected("end of file");
      } else {
        auto *a = new ExprAttrs;
        a->pos = base;
        p.binds(a, tkEof);
        e = a;
      }
    } catch (EvalError &x) {
      Str m = x.what();
      if (kind != 1 && (startsWith(m, "syntax error, unexpected end of file") || startsWith(m, "unterminated"))) return nullptr;
      // the message about the kind that went further
      if (!first || (x.pos > first->pos && x.pos <= base + text.size())) first = x;
      continue;
    }
    binds = kind;
    e->bind(senv);
    return e;
  }
  throw *first;
}

PosInfo posInfo(Pos p) {
  if (!p || !interp) return {};
  auto &v = interp->sources;
  auto it = std::upper_bound(v.begin(), v.end(), p, [](Pos x, const SrcText &s) { return x < s.base; });
  if (it == v.begin()) return {};
  --it;
  auto &l = it->lines;
  if (l.empty()) {
    l.push_back(0);
    for (size_t i = 0; (i = it->text.find('\n', i)) != Str::npos;) l.push_back((uint32_t)++i);
  }
  uint32_t off = (uint32_t)std::min<size_t>(p - it->base, it->text.size());
  auto n = std::upper_bound(l.begin(), l.end(), off) - l.begin();
  return {it->file, (int)n, (int)(off - l[(size_t)n - 1]) + 1};
}
Str posStr(Pos p) {
  auto i = posInfo(p);
  if (!i.line) return "";
  return (i.file.empty() ? "«string»" : i.file) + ":" + std::to_string(i.line) + ":" + std::to_string(i.col);
}

}  // namespace nfcast::nix
