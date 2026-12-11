// nfcast-cmake: the lexer and parser (CMake's cmake-language(7) grammar) to a flat list of commands whose flow-control
// commands know their partners.
#include <cctype>
#include <string>
#include <vector>

#include "nfcast_cmake_impl.hpp"

namespace nfcast {
namespace cmake {

namespace {

struct Lexer {
  const std::string& s;
  std::size_t p = 0;
  int line = 1;
  std::string err;
  explicit Lexer(const std::string& src) : s(src) {}

  bool eof() const { return p >= s.size(); }
  char c(std::size_t k = 0) const { return p + k < s.size() ? s[p + k] : '\0'; }
  void adv() {
    if (s[p] == '\n') ++line;
    ++p;
  }

  // At '[': the '=' count of a bracket opening "[==[", or -1.
  int bracket_open() const {
    if (c() != '[') return -1;
    std::size_t k = 1;
    while (c(k) == '=') ++k;
    return c(k) == '[' ? static_cast<int>(k - 1) : -1;
  }
  // Reads a bracket from '['; false at end of input.
  bool bracket(int eq, std::string* out) {
    p += static_cast<std::size_t>(eq) + 2;
    if (c() == '\r' && c(1) == '\n') p += 2, ++line;
    else if (c() == '\n') adv();
    std::string close = "]" + std::string(static_cast<std::size_t>(eq), '=') + "]";
    std::size_t e = s.find(close, p);
    if (e == std::string::npos) {
      err = "unterminated bracket";
      return false;
    }
    if (out) *out = s.substr(p, e - p);
    while (p < e) adv();
    p += close.size();
    return true;
  }
  // Skips a comment at '#'.
  bool comment() {
    adv();
    int eq = bracket_open();
    if (eq >= 0) return bracket(eq, nullptr);
    while (!eof() && c() != '\n') adv();
    return true;
  }

  // The arguments up to the closing ')' (or the end of input when TO_EOF).
  bool args(std::vector<Arg>& out, bool to_eof) {
    int depth = 0;
    for (;;) {
      if (eof()) {
        if (to_eof) return true;
        err = "unterminated command (missing ')')";
        return false;
      }
      char ch = c();
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
        adv();
        continue;
      }
      if (ch == '#') {
        if (!comment()) return false;
        continue;
      }
      if (ch == '(') {
        ++depth;
        adv();
        out.push_back(Arg{Arg::Unquoted, "("});
        continue;
      }
      if (ch == ')') {
        if (depth == 0) {
          if (to_eof) {
            err = "unexpected ')'";
            return false;
          }
          adv();
          return true;
        }
        --depth;
        adv();
        out.push_back(Arg{Arg::Unquoted, ")"});
        continue;
      }
      if (ch == '"') {
        adv();
        std::string t;
        for (;;) {
          if (eof()) {
            err = "unterminated quoted argument";
            return false;
          }
          char d = c();
          if (d == '\\' && p + 1 < s.size()) {
            t += d;
            adv();
            t += c();
            adv();
            continue;
          }
          if (d == '"') break;
          t += d;
          adv();
        }
        adv();
        out.push_back(Arg{Arg::Quoted, t});
        continue;
      }
      int eq = bracket_open();
      if (eq >= 0) {
        std::string t;
        if (!bracket(eq, &t)) return false;
        out.push_back(Arg{Arg::Bracket, t});
        continue;
      }
      // unquoted, with the legacy forms: a"b c"d keeps its quotes
      std::string t;
      while (!eof()) {
        char d = c();
        if (d == ' ' || d == '\t' || d == '\r' || d == '\n' || d == '(' || d == ')' || d == '#') break;
        if (d == '\\') {
          t += d;
          adv();
          if (!eof()) {
            t += c();
            adv();
          }
          continue;
        }
        if (d == '"') {
          t += d;
          adv();
          while (!eof() && c() != '"') {
            if (c() == '\\' && p + 1 < s.size()) {
              t += c();
              adv();
            }
            t += c();
            adv();
          }
          if (!eof()) {
            t += c();
            adv();
          }
          continue;
        }
        t += d;
        adv();
      }
      out.push_back(Arg{Arg::Unquoted, t});
    }
  }
};

bool ident_start(char ch) { return std::isalpha(static_cast<unsigned char>(ch)) || ch == '_'; }
bool ident_char(char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; }

}  // namespace

bool parse(const std::string& src, const std::string& file, Code& out, std::string& err) {
  Lexer L(src);
  out.file = file;
  out.cmds.clear();
  auto fail = [&](int line, const std::string& msg) {
    err = file + ":" + std::to_string(line) + ": " + msg;
    return false;
  };
  if (src.compare(0, 2, "#!") == 0)
    while (!L.eof() && L.c() != '\n') L.adv();
  for (;;) {
    while (!L.eof()) {
      char ch = L.c();
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') L.adv();
      else if (ch == '#') {
        if (!L.comment()) return fail(L.line, L.err);
      } else break;
    }
    if (L.eof()) break;
    if (!ident_start(L.c())) return fail(L.line, std::string("expected a command name, found '") + L.c() + "'");
    Cmd cmd;
    cmd.line = L.line;
    while (!L.eof() && ident_char(L.c())) {
      cmd.orig += L.c();
      L.adv();
    }
    while (L.c() == ' ' || L.c() == '\t') L.adv();
    if (L.c() != '(') return fail(L.line, "expected '(' after command name " + cmd.orig);
    L.adv();
    if (!L.args(cmd.args, false)) return fail(L.line, L.err);
    cmd.name = lower(cmd.orig);
    out.cmds.push_back(std::move(cmd));
  }
  // flow control
  struct Open {
    int idx;
    int last;  // if chains: the latest branch
  };
  std::vector<Open> st;
  std::vector<Cmd>& cs = out.cmds;
  auto closes = [](const std::string& open, const std::string& close) {
    return (open == "foreach" && close == "endforeach") || (open == "while" && close == "endwhile") ||
           (open == "function" && close == "endfunction") || (open == "macro" && close == "endmacro") ||
           (open == "block" && close == "endblock");
  };
  for (int k = 0; k < static_cast<int>(cs.size()); ++k) {
    const std::string& n = cs[k].name;
    if (n == "if" || n == "foreach" || n == "while" || n == "function" || n == "macro" || n == "block") {
      st.push_back(Open{k, k});
    } else if (n == "elseif" || n == "else") {
      if (st.empty() || cs[st.back().idx].name != "if" || cs[st.back().last].name == "else")
        return fail(cs[k].line, "A " + cs[k].orig + " command was found outside of a proper IF ENDIF structure.");
      cs[st.back().last].match = k;
      st.back().last = k;
    } else if (n == "endif") {
      if (st.empty() || cs[st.back().idx].name != "if")
        return fail(cs[k].line, "Flow control statements are not properly nested (endif).");
      cs[st.back().last].match = k;
      for (int b = st.back().idx; b >= 0 && b < k; b = cs[b].match) cs[b].end = k;
      cs[k].match = st.back().idx;
      st.pop_back();
    } else if (n == "endforeach" || n == "endwhile" || n == "endfunction" || n == "endmacro" || n == "endblock") {
      if (st.empty() || !closes(cs[st.back().idx].name, n))
        return fail(cs[k].line, "Flow control statements are not properly nested (" + cs[k].orig + ").");
      cs[st.back().idx].match = k;
      cs[k].match = st.back().idx;
      st.pop_back();
    }
  }
  if (!st.empty())
    return fail(cs[st.back().idx].line, "A logical block opening on this line (" + cs[st.back().idx].orig +
                                             ") is not closed.");
  for (Cmd& c : cs) lower_args(c.args);
  return true;
}

// The IR of an argument: which variables it references. A malformed reference is left to the expansion, which reports it.
void lower_args(std::vector<Arg>& args) {
  for (Arg& a : args) {
    a.refs.clear();
    a.dyn = a.env = false;
    if (a.kind == Arg::Bracket) continue;
    const std::string& r = a.text;
    // the references, innermost first; DEPTH counts the open ones
    std::vector<std::pair<int, std::string>> open;  // (kind: 0 ${, 1 $ENV{, 2 $CACHE{; the literal name so far)
    std::vector<bool> computed;
    for (std::size_t p = 0; p < r.size();) {
      char c = r[p];
      if (c == '\\') {
        p += 2;
        continue;
      }
      if (c == '$') {
        int kind = -1;
        std::size_t len = 0;
        if (r.compare(p, 2, "${") == 0) kind = 0, len = 2;
        else if (r.compare(p, 5, "$ENV{") == 0) kind = 1, len = 5;
        else if (r.compare(p, 7, "$CACHE{") == 0) kind = 2, len = 7;
        if (kind >= 0) {
          if (!open.empty()) computed.back() = true;  // the enclosing name is computed
          open.emplace_back(kind, std::string());
          computed.push_back(false);
          p += len;
          continue;
        }
      }
      if (c == '}' && !open.empty()) {
        auto ref = open.back();
        bool dyn = computed.back();
        open.pop_back();
        computed.pop_back();
        if (ref.first == 1) a.env = true;
        else if (dyn) a.dyn = true;
        else a.refs.push_back(ref.second);
        ++p;
        continue;
      }
      if (!open.empty()) open.back().second += c;
      ++p;
    }
  }
}

bool parse_args(const std::string& src, std::vector<Arg>& out) {
  Lexer L(src);
  if (!L.args(out, true)) return false;
  lower_args(out);
  return true;
}

}  // namespace cmake
}  // namespace nfcast
