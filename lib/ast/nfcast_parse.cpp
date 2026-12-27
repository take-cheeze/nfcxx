// nfcast: the lexer and the recursive-descent parser. The parser resolves names while it parses (a local is a frame slot, a
// captured local is boxed in a Cell, anything else is a global) and builds the AST with the node factories.
#include <algorithm>
#include <cctype>
#include <cstdio>

#include "nfcast_impl.hpp"

namespace nfcast {

namespace {

enum Tok {
  // single characters stand for themselves; the rest start above 256
  TK_AND = 257, TK_BREAK, TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION, TK_GOTO, TK_IF, TK_IN, TK_LOCAL,
  TK_NIL, TK_NOT, TK_OR, TK_REPEAT, TK_RETURN, TK_THEN, TK_TRUE, TK_UNTIL, TK_WHILE,
  TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE, TK_SHL, TK_SHR, TK_DBCOLON, TK_EOS,
  TK_FLT, TK_INT, TK_NAME, TK_STRING,
  // the LuaJIT 3.0 syntax (State::ext_syntax, docs/notes/luajit.md)
  TK_SAR, TK_ARROW, TK_NAV, TK_COAL, TK_AND2, TK_OR2, TK_NE2
};

const char* const kTokNames[] = {"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in",
                                 "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while", "//",
                                 "..", "...", "==", ">=", "<=", "~=", "<<", ">>", "::", "<eof>", "<number>", "<integer>",
                                 "<name>", "<string>", "~>>", "->", "?.", "??", "&&", "||", "!="};

struct ParseError {
  std::string msg;
};

struct Token {
  int type = TK_EOS;
  std::string text;  // names, strings
  Value num;         // numbers
  int line = 1;
};

const int kMaxLevels = 200;

class Lexer {
 public:
  Lexer(std::string_view src, const std::string& chunk, bool ext, bool lua51) : s_(src), chunk_(chunk), ext_(ext), lua51_(lua51) {}

  int line = 1;
  int lastline = 1;
  Token t, ahead;
  bool has_ahead = false;

  void next() {
    lastline = line;
    if (has_ahead) {
      t = ahead;
      has_ahead = false;
    } else {
      lex(t);
    }
  }
  const Token& peek() {
    if (!has_ahead) {
      lex(ahead);
      has_ahead = true;
    }
    return ahead;
  }

  [[noreturn]] void error(const std::string& msg, int tok) { error_at(line, msg, tok); }
  [[noreturn]] void error_at(int at, const std::string& msg, int tok) {
    std::string m = chunk_ + ":" + std::to_string(at) + ": " + msg;
    if (tok) m += " near " + token_text(tok);
    throw ParseError{m};
  }
  std::string token_text(int tok) const {
    if (tok == TK_NAME || tok == TK_STRING || tok == TK_FLT || tok == TK_INT) return "'" + (buf_for_error_.empty() ? t.text : buf_for_error_) + "'";
    if (tok == TK_EOS) return "<eof>";
    return "'" + tok2str(tok) + "'";
  }
  const std::string& chunk() const { return chunk_; }  // changed by a line directive `# 12 "file"`
  // The source right after the current token is CH (no lookahead taken): `+=` is two tokens with nothing between them.
  bool raw_next_is(char ch) const { return !has_ahead && cur() == static_cast<unsigned char>(ch); }
  void skip_raw() { ++pos_; }
  // The next token is `->` (a short function `x -> x + 1`), looking past blanks only and taking no token.
  bool arrow_follows() {
    if (has_ahead) return ahead.type == TK_ARROW;
    std::size_t k = 0;
    while (at(k) == ' ' || at(k) == '\t' || at(k) == '\n' || at(k) == '\r') ++k;
    return at(k) == '-' && at(k + 1) == '>';
  }

  static std::string tok2str(int tok) {
    if (tok < 257) {
      if (std::isprint(tok)) return std::string(1, static_cast<char>(tok));
      char b[32];
      std::snprintf(b, sizeof b, "<\\%d>", tok);
      return b;
    }
    return kTokNames[tok - 257];
  }

 private:
  std::string_view s_;
  std::string chunk_;
  bool ext_;
  bool lua51_;
  std::size_t pos_ = 0;
  std::size_t linestart_ = 0;  // where the current line starts: a line directive has its '#' there
  std::string buf_for_error_;

  int cur() const { return pos_ < s_.size() ? static_cast<unsigned char>(s_[pos_]) : -1; }
  int at(std::size_t k) const { return pos_ + k < s_.size() ? static_cast<unsigned char>(s_[pos_ + k]) : -1; }

  void newline() {
    int old = cur();
    ++pos_;
    int c = cur();
    if ((c == '\n' || c == '\r') && c != old) ++pos_;  // \r\n or \n\r is one line break
    ++line;
    linestart_ = pos_;
  }

  // `# 123 "name"` at the start of a line (LuaJIT 3.0): the next line is line 123 (of the chunk "name"). False, with nothing
  // consumed, when the '#' is not followed by a number: then it is the length operator.
  static std::string string_chunk(const std::string& src) {
    std::size_t nl = src.find('\n'), len = nl == std::string::npos ? src.size() : nl;
    if (nl == std::string::npos && src.size() < 45) return "[string \"" + src + "\"]";
    return "[string \"" + src.substr(0, len > 45 ? 45 : len) + "...\"]";
  }
  bool line_directive() {
    std::size_t k = 1;
    while (at(k) == ' ' || at(k) == '\t') ++k;
    if (!std::isdigit(at(k))) return false;
    long n = 0;
    while (std::isdigit(at(k))) {
      if (n >= (0x7fffff00L - 9) / 10) error("malformed line directive", 0);
      n = n * 10 + (at(k) - '0');
      ++k;
    }
    while (at(k) == ' ' || at(k) == '\t') ++k;
    std::string name;
    bool named = false;
    if (at(k) == '"') {  // a string with Lua's escapes, but on this line (`\z` or `\` before a line break is malformed)
      pos_ += k;
      k = 0;
      Token tk;
      int l0 = line;
      read_string('"', tk);
      if (line != l0) error("malformed line directive", 0);
      name = tk.text;
      named = true;
      while (at(k) == ' ' || at(k) == '\t') ++k;
    }
    if (at(k) != -1 && at(k) != '\n' && at(k) != '\r') error("malformed line directive", 0);
    pos_ += k;
    if (cur() != -1) newline();
    line = static_cast<int>(n);
    // A name that starts with '=' or '@' is shown without it, any other name as a file (LuaJIT prepends '@'), except one that starts
    // with a space: that is a string chunk, as luaO_chunkid shows it.
    if (named) {
      if (!name.empty() && (name[0] == '=' || name[0] == '@')) chunk_ = name.substr(1);
      else if (!name.empty() && name[0] == ' ') chunk_ = string_chunk(name);
      else chunk_ = name;
    }
    return true;
  }

  void lex(Token& tok) {
    buf_for_error_.clear();
    tok.text.clear();
    for (;;) {
      int c = cur();
      switch (c) {
        case -1: tok.type = TK_EOS; tok.line = line; return;
        case '\n':
        case '\r': newline(); continue;
        case ' ':
        case '\f':
        case '\t':
        case '\v': ++pos_; continue;
        case '-':
          if (ext_ && at(1) == '>') {
            pos_ += 2;
            tok.type = TK_ARROW;
            tok.line = line;
            return;
          }
          if (at(1) != '-') {
            ++pos_;
            tok.type = '-';
            tok.line = line;
            return;
          }
          pos_ += 2;
          if (cur() == '[') {
            std::size_t save = pos_;
            int sep = long_sep();
            if (sep >= 2) {
              std::string dummy;
              read_long(dummy, sep, "comment");
              continue;
            }
            pos_ = save;
          }
          while (cur() != -1 && cur() != '\n' && cur() != '\r') ++pos_;
          continue;
        case '[': {
          std::size_t save = pos_;
          int sep = long_sep();
          if (sep >= 2) {
            tok.line = line;
            read_long(tok.text, sep, "string");
            tok.type = TK_STRING;
            return;
          }
          pos_ = save + 1;
          if (sep == 0) error("invalid long string delimiter", TK_STRING);
          tok.type = '[';
          tok.line = line;
          return;
        }
        case '=': return two('=', TK_EQ, '=', tok);
        case '<':
          ++pos_;
          tok.line = line;
          if (cur() == '=') {
            ++pos_;
            tok.type = TK_LE;
          } else if (cur() == '<') {
            ++pos_;
            tok.type = TK_SHL;
          } else {
            tok.type = '<';
          }
          return;
        case '>':
          ++pos_;
          tok.line = line;
          if (cur() == '=') {
            ++pos_;
            tok.type = TK_GE;
          } else if (cur() == '>') {
            ++pos_;
            tok.type = TK_SHR;
          } else {
            tok.type = '>';
          }
          return;
        case '/': return two('/', TK_IDIV, '/', tok);
        case '~':
          if (ext_ && at(1) == '>') {
            if (at(2) != '>') {
              ++pos_;
              error("unexpected symbol", '~');
            }
            pos_ += 3;
            tok.type = TK_SAR;
            tok.line = line;
            return;
          }
          return two('=', TK_NE, '~', tok);
        case '!':
          if (!ext_) break;
          return two('=', TK_NE2, '!', tok);
        case '&':
          if (!ext_) break;
          return two('&', TK_AND2, '&', tok);
        case '|':
          if (!ext_) break;
          return two('|', TK_OR2, '|', tok);
        case '?':
          if (!ext_) break;
          tok.line = line;
          if (at(1) == '.') {
            pos_ += 2;
            tok.type = TK_NAV;
          } else if (at(1) == '?') {
            pos_ += 2;
            tok.type = TK_COAL;
          } else {
            ++pos_;
            tok.type = '?';
          }
          return;
        case '#':
          if (ext_ && pos_ == linestart_ && line_directive()) continue;
          break;
        case ':': return two(':', TK_DBCOLON, ':', tok);
        case '"':
        case '\'': read_string(c, tok); return;
        case '.':
          if (at(1) == '.') {
            tok.line = line;
            if (at(2) == '.') {
              pos_ += 3;
              tok.type = TK_DOTS;
            } else {
              pos_ += 2;
              tok.type = TK_CONCAT;
            }
            return;
          }
          if (!std::isdigit(at(1))) {
            ++pos_;
            tok.type = '.';
            tok.line = line;
            return;
          }
          read_numeral(tok);
          return;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
          read_numeral(tok);
          return;
        default:
          if (std::isalpha(c) || c == '_') {
            std::size_t b = pos_;
            while (cur() != -1 && (std::isalnum(cur()) || cur() == '_')) ++pos_;
            tok.text.assign(s_.data() + b, pos_ - b);
            tok.line = line;
            tok.type = TK_NAME;
            for (int k = 0; k <= TK_WHILE - TK_AND; ++k)
              if (tok.text == kTokNames[k] && !(lua51_ && TK_AND + k == TK_GOTO)) {
                tok.type = TK_AND + k;
                break;
              }
            return;
          }
          ++pos_;
          tok.type = c;
          tok.line = line;
          return;
      }
      ++pos_;  // a character that is a token by itself (the cases above that break out of the switch)
      tok.type = c;
      tok.line = line;
      return;
    }
  }

  void two(int second, int both, int single, Token& tok) {
    ++pos_;
    tok.line = line;
    if (cur() == second) {
      ++pos_;
      tok.type = both;
    } else {
      tok.type = single;
    }
  }

  // After a '[': the number of '=' if followed by another '[' (2 + count), 1 if it was just '[', 0 for "[=" without '['.
  int long_sep() {
    std::size_t save = pos_;
    ++pos_;  // the first '['
    std::size_t n = 0;
    while (cur() == '=') {
      ++pos_;
      ++n;
    }
    int r = cur() == '[' ? static_cast<int>(n) + 2 : (n == 0 ? 1 : 0);
    if (r < 2) pos_ = save;
    else ++pos_;  // the second '['
    return r;
  }

  void read_long(std::string& out, int sep, const char* what) {
    int count = sep - 2;
    int startline = line;
    if (cur() == '\n' || cur() == '\r') newline();  // the first newline is skipped
    for (;;) {
      int c = cur();
      if (c == -1) {
        std::string m = std::string("unfinished long ") + what + " (starting at line " + std::to_string(startline) + ")";
        error(m, TK_EOS);
      }
      if (c == ']') {
        std::size_t save = pos_;
        ++pos_;
        int n = 0;
        while (cur() == '=') {
          ++pos_;
          ++n;
        }
        if (cur() == ']' && n == count) {
          ++pos_;
          return;
        }
        pos_ = save + 1;
        out.push_back(']');
      } else if (c == '\n' || c == '\r') {
        out.push_back('\n');
        newline();
      } else {
        out.push_back(static_cast<char>(c));
        ++pos_;
      }
    }
  }

  static int hexval(int c) { return std::isdigit(c) ? c - '0' : (std::tolower(c) - 'a' + 10); }

  void utf8_encode(std::string& out, unsigned long x) {
    if (x < 0x80) {
      out.push_back(static_cast<char>(x));
      return;
    }
    char b[8];
    int n = 1;
    unsigned mfb = 0x3f;
    do {
      b[8 - (n++)] = static_cast<char>(0x80 | (x & 0x3f));
      x >>= 6;
      mfb >>= 1;
    } while (x > mfb);
    b[8 - n] = static_cast<char>((~mfb << 1) | x);
    out.append(b + 8 - n, static_cast<std::size_t>(n));
  }

  void read_string(int delim, Token& tok) {
    tok.line = line;
    tok.type = TK_STRING;
    ++pos_;
    std::string& out = tok.text;
    for (;;) {
      int c = cur();
      if (c == delim) {
        ++pos_;
        return;
      }
      switch (c) {
        case -1: buf_for_error_ = std::string(1, static_cast<char>(delim)) + out; error("unfinished string", TK_EOS);
        case '\n':
        case '\r': buf_for_error_ = std::string(1, static_cast<char>(delim)) + out; error("unfinished string", TK_STRING);
        case '\\': {
          ++pos_;
          int e = cur();
          if (lua51_ && e != -1 && !std::isdigit(e) && e != '\n' && e != '\r' && !std::strchr("abfnrtv", e)) {
            out.push_back(static_cast<char>(e));
            ++pos_;
            continue;
          }
          switch (e) {
            case 'a': out.push_back('\a'); ++pos_; break;
            case 'b': out.push_back('\b'); ++pos_; break;
            case 'f': out.push_back('\f'); ++pos_; break;
            case 'n': out.push_back('\n'); ++pos_; break;
            case 'r': out.push_back('\r'); ++pos_; break;
            case 't': out.push_back('\t'); ++pos_; break;
            case 'v': out.push_back('\v'); ++pos_; break;
            case '\\': out.push_back('\\'); ++pos_; break;
            case '"': out.push_back('"'); ++pos_; break;
            case '\'': out.push_back('\''); ++pos_; break;
            case '\n':
            case '\r': out.push_back('\n'); newline(); break;
            case 'x': {
              ++pos_;
              int v = 0;
              for (int k = 0; k < 2; ++k) {
                if (!std::isxdigit(cur())) {
                  buf_for_error_ = "\\x";
                  error("hexadecimal digit expected", TK_STRING);
                }
                v = v * 16 + hexval(cur());
                ++pos_;
              }
              out.push_back(static_cast<char>(v));
              break;
            }
            case 'z': {
              ++pos_;
              while (cur() != -1 && std::isspace(cur())) {
                if (cur() == '\n' || cur() == '\r') newline();
                else ++pos_;
              }
              break;
            }
            case 'u': {
              ++pos_;
              if (cur() != '{') error("missing '{' in \\u{xxxx}", TK_STRING);
              ++pos_;
              unsigned long r = 0;
              if (!std::isxdigit(cur())) error("hexadecimal digit expected", TK_STRING);
              while (std::isxdigit(cur())) {
                r = r * 16 + static_cast<unsigned long>(hexval(cur()));
                if (r > 0x7FFFFFFFul) error("UTF-8 value too large", TK_STRING);
                ++pos_;
              }
              if (cur() != '}') error("missing '}' in \\u{xxxx}", TK_STRING);
              ++pos_;
              utf8_encode(out, r);
              break;
            }
            default: {
              if (!std::isdigit(e)) {
                buf_for_error_ = "\\" + std::string(1, static_cast<char>(e));
                error("invalid escape sequence", TK_STRING);
              }
              int v = 0;
              for (int k = 0; k < 3 && std::isdigit(cur()); ++k) {
                v = v * 10 + (cur() - '0');
                ++pos_;
              }
              if (v > 255) error("decimal escape too large", TK_STRING);
              out.push_back(static_cast<char>(v));
              break;
            }
          }
          break;
        }
        default: out.push_back(static_cast<char>(c)); ++pos_; break;
      }
    }
  }

  void read_numeral(Token& tok) {
    tok.line = line;
    std::size_t b = pos_;
    const char* expo = "Ee";
    // LuaJIT 3.0: underscores between the digits are dropped (`1_000_000`, `0x_ff`), in source text only (tonumber keeps Lua's rules)
    bool under = false;
    auto skip_under = [&] {
      while (ext_ && cur() == '_') {
        ++pos_;
        under = true;
      }
    };
    if (cur() == '0') {
      std::size_t k = 1;
      while (ext_ && at(k) == '_') ++k;
      if (at(k) == 'x' || at(k) == 'X') {
        expo = "Pp";
        pos_ += k + 1;
        under = k > 1;
      }
    }
    for (;;) {
      skip_under();
      int c = cur();
      if (c != -1 && std::strchr(expo, c) && c != 0) {
        ++pos_;
        if (cur() == '+' || cur() == '-') ++pos_;
      } else if (c != -1 && (std::isxdigit(c) || c == '.')) {
        ++pos_;
      } else {
        break;
      }
    }
    if (cur() != -1 && (std::isalpha(cur()) || cur() == '_')) ++pos_;  // a letter right after a number is malformed
    std::string text(s_.data() + b, pos_ - b);
    if (under) text.erase(std::remove(text.begin(), text.end(), '_'), text.end());
    Value v;
    if (!string_to_number(text, &v)) {
      buf_for_error_ = text;
      error("malformed number", TK_FLT);
    }
    if (lua51_ && v.t == T_INT) v = Value::number(static_cast<double>(v.i));
    tok.num = v;
    tok.text = text;
    tok.type = v.t == T_INT ? TK_INT : TK_FLT;
  }
};

// ---- the parser ---------------------------------------------------------------------------------------------------------------
struct FuncState {
  FuncState* parent = nullptr;
  Proto* proto = nullptr;
  std::vector<std::unique_ptr<VarInfo>> owned;
  std::vector<VarInfo*> actives;
  int nslots = 0;  // the next free slot
  int maxslots = 0;
  int loops = 0;
  // The loops being parsed, innermost last: for a `repeat`, the `continue`s of its body with their line and the locals active at
  // each (the condition after `until` must not see a local that a `continue` jumped over).
  struct Loop {
    bool repeat = false;
    std::vector<std::pair<int, std::vector<VarInfo*>>> conts;
  };
  std::vector<Loop> loopstack;
  // The named vararg `...name` (LuaJIT 3.0) of this function: how often its name is read, and the reads that are `name[k]` or
  // `name.n` (not assigned to). When every read is one of those and no closure captures it, the table is never built.
  VarInfo* va = nullptr;
  int va_refs = 0;
  bool va_escape = false;
  std::vector<Node*> va_reads;
};

// Expression flags (LuaJIT's EXPR_F_*): NORES, the expression is a statement (no short function `x -> ...`); NOCOLON, the middle
// of `c ? a : b`, where `:` ends the expression instead of starting a method call (`c ? (o:m()) : d`); NONAV, an assignment target
// after the first (safe navigation does not mix with a multiple assignment).
enum { F_NORES = 1, F_NOCOLON = 2, F_NONAV = 4 };

class Parser {
 public:
  Parser(State& S, std::string_view code, const std::string& chunk)
      : S_(S), lx_(code, chunk, S.ext_syntax, S.lua51), chunk_(chunk), ext_(S.ext_syntax) {}

  Proto* parse_main() {
    Proto* P = new Proto();
    P->chunk = chunk_;
    P->name = "main chunk";
    P->linedefined = 0;
    FuncState fs;
    fs.proto = P;
    P->vararg = true;
    fs_ = &fs;
    try {
      lx_.next();
      Node* body = block();
      if (lx_.t.type != TK_EOS) lx_.error("'<eof>' expected", lx_.t.type);
      finish_function(fs, body);
      if (S_.bind_globals) bind_globals();
    } catch (...) {
      fs_ = nullptr;
      P->release();
      throw;
    }
    fs_ = nullptr;
    return P;
  }

 private:
  State& S_;
  Lexer lx_;
  std::string chunk_;
  FuncState* fs_ = nullptr;
  int levels_ = 0;
  bool ext_;  // State::ext_syntax: the LuaJIT 3.0 syntax

  void enter_loop(bool repeat) {
    ++fs_->loops;
    fs_->loopstack.emplace_back();
    fs_->loopstack.back().repeat = repeat;
  }
  void leave_loop() {
    --fs_->loops;
    fs_->loopstack.pop_back();
  }
  // A frame slot for a value the parser keeps between two nodes (a link of `a?.b`, the table of `t[k] += v`): never named,
  // freed with the enclosing block.
  int hidden_slot() {
    VarInfo* v = new_local("(temp)");
    return v->slot;
  }
  static std::string desc_of(Node* n) {
    std::string d;
    n->describe(d);
    return d;
  }

  Proto& P() { return *fs_->proto; }

  // ---- tokens ----
  bool test_next(int tok) {
    if (lx_.t.type == tok) {
      lx_.next();
      return true;
    }
    return false;
  }
  void check(int tok) {
    if (lx_.t.type != tok) lx_.error("'" + Lexer::tok2str(tok) + "' expected", lx_.t.type);
  }
  void check_next(int tok) {
    check(tok);
    lx_.next();
  }
  void check_match(int what, int who, int where) {
    if (!test_next(what)) {
      if (where == lx_.t.line) {
        lx_.error("'" + Lexer::tok2str(what) + "' expected", lx_.t.type);
      } else {
        lx_.error("'" + Lexer::tok2str(what) + "' expected (to close '" + Lexer::tok2str(who) + "' at line " + std::to_string(where) + ")",
                  lx_.t.type);
      }
    }
  }
  std::string check_name() {
    check(TK_NAME);
    std::string n = lx_.t.text;
    lx_.next();
    return n;
  }
  struct Level {
    Parser& p;
    explicit Level(Parser& pp) : p(pp) {
      if (++p.levels_ > kMaxLevels) p.lx_.error("chunk has too many syntax levels", 0);
    }
    ~Level() { --p.levels_; }
  };

  String* intern(const std::string& s) {
    String* r = S_.str(s);
    P().consts.push_back(r);
    return r;
  }

  // ---- scopes and names ----
  VarInfo* new_local(const std::string& name) {
    FuncState& fs = *fs_;
    if (ext_ && !name.empty() && name[0] != '(')  // LuaJIT 3.0: a `const` may not be shadowed while it is visible
      for (FuncState* f = &fs; f; f = f->parent)
        for (VarInfo* a : f->actives)
          if (a->kw_const && a->name == name) lx_.error("attempt to re-declare const variable '" + name + "'", 0);
    auto vi = std::make_unique<VarInfo>();
    vi->name = name;
    vi->slot = fs.nslots++;
    if (fs.nslots > fs.maxslots) fs.maxslots = fs.nslots;
    VarInfo* r = vi.get();
    fs.owned.push_back(std::move(vi));
    return r;
  }
  void activate(VarInfo* v) { fs_->actives.push_back(v); }
  VarInfo* find_local(FuncState& fs, const std::string& name) {
    for (std::size_t i = fs.actives.size(); i > 0; --i)
      if (fs.actives[i - 1]->name == name) return fs.actives[i - 1];
    return nullptr;
  }
  int find_upvalue(FuncState& fs, const std::string& name) {
    for (std::size_t i = 0; i < fs.proto->upvals.size(); ++i)
      if (fs.proto->upvals[i].name == name) return static_cast<int>(i);
    if (!fs.parent) return -1;
    VarInfo* v = find_local(*fs.parent, name);
    UpvalDesc d;
    d.name = name;
    if (v) {
      v->captured = true;
      d.from_local = true;
      d.index = static_cast<std::uint32_t>(v->slot);
      d.is_const = v->is_const;
      d.int_zero = v->int_zero;
    } else {
      int pi = find_upvalue(*fs.parent, name);
      if (pi < 0) return -1;
      d.from_local = false;
      d.index = static_cast<std::uint32_t>(pi);
      d.is_const = fs.parent->proto->upvals[static_cast<std::size_t>(pi)].is_const;
      d.int_zero = fs.parent->proto->upvals[static_cast<std::size_t>(pi)].int_zero;
    }
    fs.proto->upvals.push_back(d);
    return static_cast<int>(fs.proto->upvals.size()) - 1;
  }

  struct Scope {
    std::size_t nactives;
    int nslots;
  };
  Scope enter_scope() { return Scope{fs_->actives.size(), fs_->nslots}; }
  void leave_scope(const Scope& s) {
    fs_->actives.resize(s.nactives);
    fs_->nslots = s.nslots;
  }

  Node* var_node(const std::string& name, int line) {
    if (VarInfo* v = find_local(*fs_, name)) {
      if (v->is_const) {
        // reading a constant is fine; assignment is checked where it happens
      }
      if (v == fs_->va) ++fs_->va_refs;
      return n_local(P(), line, v);
    }
    int up = find_upvalue(*fs_, name);
    if (up >= 0) return n_upval(P(), line, up, intern(name));
    return n_global(P(), line, intern(name));
  }

  // ---- statements ----
  bool block_follow(bool with_until) const {
    switch (lx_.t.type) {
      case TK_ELSE:
      case TK_ELSEIF:
      case TK_END:
      case TK_EOS: return true;
      case TK_UNTIL: return with_until;
      default: return false;
    }
  }

  Node* block() {
    Scope sc = enter_scope();
    int line = lx_.t.line;
    std::vector<Node*> stmts = statlist();
    leave_scope(sc);
    return n_block(P(), line, std::move(stmts));
  }

  std::vector<Node*> statlist() {
    std::vector<Node*> out;
    while (!block_follow(true)) {
      if (lx_.t.type == TK_RETURN) {
        out.push_back(retstat());
        break;
      }
      bool last = false;
      Node* s = statement(&last);
      if (s) out.push_back(s);
      if (last) {  // `continue`, like `return`, ends its block (a `;` may follow)
        test_next(';');
        break;
      }
    }
    return out;
  }

  Node* statement(bool* last = nullptr) {
    Level lv(*this);
    int line = lx_.t.line;
    if (ext_ && lx_.t.type == TK_NAME) {  // the soft keywords of LuaJIT 3.0
      if (lx_.t.text == "continue") {
        int nt = lx_.peek().type;
        if (nt == TK_END || nt == TK_ELSE || nt == TK_ELSEIF || nt == TK_UNTIL || nt == TK_EOS || nt == ';') {
          lx_.next();
          if (fs_->loops == 0) lx_.error_at(line, "no loop to continue", 0);
          FuncState::Loop& lp = fs_->loopstack.back();
          if (lp.repeat) lp.conts.emplace_back(line, fs_->actives);
          if (last) *last = true;
          return n_continue(P(), line);
        }
      } else if (lx_.t.text == "const") {
        int nt = lx_.peek().type;
        if (nt == TK_NAME || nt == TK_FUNCTION) {
          lx_.next();
          if (test_next(TK_FUNCTION)) return localfunc(line, true);
          return localstat(line, true);
        }
      }
    }
    switch (lx_.t.type) {
      case ';': lx_.next(); return nullptr;
      case TK_IF: return ifstat(line);
      case TK_WHILE: {
        lx_.next();
        Node* cond = expr();
        check_next(TK_DO);
        enter_loop(false);
        Node* body = block();
        leave_loop();
        check_match(TK_END, TK_WHILE, line);
        return n_while(P(), line, cond, body);
      }
      case TK_DO: {
        lx_.next();
        Node* b = block();
        check_match(TK_END, TK_DO, line);
        return b;
      }
      case TK_FOR: return forstat(line);
      case TK_REPEAT: {
        lx_.next();
        Scope sc = enter_scope();  // the condition sees the body's locals
        enter_loop(true);
        int bl = lx_.t.line;
        std::vector<Node*> stmts = statlist();
        // A `continue` goes to the condition, which sees the locals of the body: none of them may be declared after it.
        for (const auto& c : fs_->loopstack.back().conts) {
          std::size_t i = 0;
          while (i < c.second.size() && i < fs_->actives.size() && c.second[i] == fs_->actives[i]) ++i;
          if (i < fs_->actives.size())
            lx_.error_at(c.first, "<continue> jumps into the scope of local '" + fs_->actives[i]->name + "'", 0);
        }
        leave_loop();
        Node* body = n_block(P(), bl, std::move(stmts));
        check_match(TK_UNTIL, TK_REPEAT, line);
        Node* cond = expr();
        leave_scope(sc);
        return n_repeat(P(), line, body, cond);
      }
      case TK_FUNCTION: return funcstat(line);
      case TK_LOCAL:
        lx_.next();
        if (test_next(TK_FUNCTION)) return localfunc(line);
        return localstat(line);
      case TK_DBCOLON: lx_.error("goto and labels are not supported", 0);
      case TK_RETURN: return retstat();
      case TK_BREAK:
        lx_.next();
        if (fs_->loops == 0) lx_.error("break outside a loop at line " + std::to_string(line), 0);
        return n_break(P(), line);
      case TK_GOTO: lx_.error("goto and labels are not supported", 0);
      default: return exprstat(line);
    }
  }

  Node* ifstat(int line) {
    std::vector<Node*> conds, blocks;
    Node* els = nullptr;
    while (lx_.t.type == TK_IF || lx_.t.type == TK_ELSEIF) {
      lx_.next();
      conds.push_back(expr());
      check_next(TK_THEN);
      blocks.push_back(block());
    }
    if (test_next(TK_ELSE)) els = block();
    check_match(TK_END, TK_IF, line);
    return n_if(P(), line, std::move(conds), std::move(blocks), els);
  }

  Node* forstat(int line) {
    lx_.next();
    std::string n1 = check_name();
    if (lx_.t.type == '=') {
      lx_.next();
      Node* start = expr();
      check_next(',');
      Node* limit = expr();
      Node* step = nullptr;
      if (test_next(',')) step = expr();
      check_next(TK_DO);
      Scope sc = enter_scope();
      VarInfo* v = new_local(n1);
      activate(v);
      enter_loop(false);
      Node* body = block();
      leave_loop();
      leave_scope(sc);
      check_match(TK_END, TK_FOR, line);
      return n_fornum(P(), line, v, start, limit, step, body);
    }
    if (lx_.t.type != ',' && lx_.t.type != TK_IN) lx_.error("'=' or 'in' expected", lx_.t.type);
    std::vector<std::string> names{n1};
    while (test_next(',')) names.push_back(check_name());
    check_next(TK_IN);
    std::vector<Node*> exprs = explist();
    check_next(TK_DO);
    Scope sc = enter_scope();
    int hidden = fs_->nslots;  // three slots for the iterator function, the state and the control variable
    for (int k = 0; k < 3; ++k) {
      VarInfo* h = new_local("(for state)");
      activate(h);
    }
    std::vector<VarInfo*> vars;
    for (const std::string& n : names) vars.push_back(new_local(n));
    for (VarInfo* v : vars) activate(v);
    enter_loop(false);
    Node* body = block();
    leave_loop();
    leave_scope(sc);
    check_match(TK_END, TK_FOR, line);
    return n_forin(P(), line, std::move(vars), std::move(exprs), hidden, body);
  }

  Node* funcstat(int line) {
    lx_.next();  // 'function'
    int nline = lx_.t.line;
    std::string name = check_name();
    std::string full = name;
    Node* target = var_node(name, nline);
    bool method = false;
    std::string last = name;
    while (lx_.t.type == '.' || lx_.t.type == ':') {
      bool colon = lx_.t.type == ':';
      lx_.next();
      std::string key = check_name();
      full += (colon ? ":" : ".") + key;
      last = key;
      target = n_index(P(), nline, target, n_const(P(), nline, Value::str(intern(key))));
      if (colon) {
        method = true;
        break;
      }
    }
    note_write(target);
    Node* fn = body(method, line, method ? "method '" + last + "'" : "function '" + full + "'");
    return n_assign(P(), line, std::vector<Node*>{target}, std::vector<Node*>{fn});
  }

  Node* localfunc(int line, bool kw_const = false) {
    std::string name = check_name();
    VarInfo* v = new_local(name);
    v->is_const = v->kw_const = kw_const;
    activate(v);  // visible inside its own body, for recursion
    Node* fn = body(false, line, "local '" + name + "'");
    return n_localfunc(P(), line, v, fn);
  }

  Node* localstat(int line, bool kw_const = false) {
    std::vector<std::string> names;
    std::vector<int> attribs;
    do {
      names.push_back(check_name());
      int attrib = 0;
      if (test_next('<')) {
        std::string a = check_name();
        if (a == "const") attrib = 1;
        else if (a == "close") lx_.error("to-be-closed variables are not supported", 0);
        else lx_.error("unknown attribute '" + a + "'", 0);
        check_next('>');
      }
      attribs.push_back(attrib);
    } while (test_next(','));
    std::vector<Node*> exprs;
    if (test_next('=')) exprs = explist();
    std::vector<VarInfo*> vars;
    for (std::size_t i = 0; i < names.size(); ++i) {
      VarInfo* v = new_local(names[i]);
      v->is_const = attribs[i] == 1 || kw_const;
      v->kw_const = kw_const;
      vars.push_back(v);
    }
    // Lua's compiler keeps the last variable of a declaration as a compile-time constant when it is <const>, there is a value
    // for each name and its value is a constant (lparser.c, localstat). Only the integer zero matters here (Node::sub_zero).
    Value k;
    if (vars.back()->is_const && exprs.size() == vars.size() && exprs.back()->const_number(&k) && k.t == T_INT && k.i == 0)
      vars.back()->int_zero = true;
    for (VarInfo* v : vars) activate(v);
    return n_localdecl(P(), line, std::move(vars), std::move(exprs));
  }

  Node* retstat() {
    int line = lx_.t.line;
    lx_.next();  // 'return'
    std::vector<Node*> exprs;
    if (!block_follow(true) && lx_.t.type != ';') exprs = explist();
    if (!exprs.empty()) exprs.back() = one_nav(exprs.back());
    test_next(';');
    return n_return(P(), line, std::move(exprs));
  }

  bool assignable(Node* n) {
    // locals, upvalues, globals and indexed expressions are assignable; the factories tell them apart
    return n->target_kind() != 0;
  }

  void check_const_assign(Node* n) {
    note_write(n);
    if (fs_->va && std::find(fs_->va_reads.begin(), fs_->va_reads.end(), n) != fs_->va_reads.end()) fs_->va_escape = true;
    if (n->target_kind() == 1) {
      VarInfo* v = n->target_var();
      if (v && v->is_const) lx_.error("attempt to assign to const variable '" + v->name + "'", 0);
    } else if (n->target_kind() == 2) {
      int idx = n->upval_index();
      if (idx >= 0 && fs_->proto->upvals[static_cast<std::size_t>(idx)].is_const)
        lx_.error("attempt to assign to const variable '" + fs_->proto->upvals[static_cast<std::size_t>(idx)].name + "'", 0);
    }
  }

  Node* exprstat(int line) {
    std::vector<Node*> guards;  // the links of a safe navigation chain `a?.b.c = v` (LuaJIT 3.0): the statement runs if none is nil
    Node* first = suffixedexp(F_NORES, &guards);
    Node* st;
    int cop = compound_op();
    if (cop >= 0) {
      st = compound(first, cop, lx_.t.line, line);
    } else if (lx_.t.type == '=' || lx_.t.type == ',') {
      if (!guards.empty() && lx_.t.type == ',') lx_.error("syntax error", lx_.t.type);
      std::vector<Node*> targets{first};
      while (test_next(',')) targets.push_back(suffixedexp(F_NONAV));
      for (Node* t : targets) {
        if (!assignable(t)) lx_.error("syntax error", lx_.t.type);
        check_const_assign(t);
      }
      check_next('=');
      std::vector<Node*> exprs = explist();
      st = n_assign(P(), line, std::move(targets), std::move(exprs));
    } else {
      if (lx_.t.type == TK_NE2) lx_.error("'=' expected", '!');  // `a != b` is no xor assignment: that is `a ~= b`
      if (!first->is_call()) lx_.error("syntax error", lx_.t.type);
      st = n_callstat(P(), line, first);
    }
    if (!guards.empty()) st = n_if(P(), line, std::vector<Node*>{guard_chain(guards, line)}, std::vector<Node*>{st}, nullptr);
    return st;
  }

  // ---- compound assignment and safe navigation (LuaJIT 3.0, docs/notes/luajit.md) ----
  // The operator of a compound assignment `t op= v` that starts at the current token, or -1. The `=` must follow the operator
  // with nothing between (`+=`, not `+ =`). `a ~= b` as a statement is the xor assignment: the comparison is no statement.
  int compound_op() {
    if (!ext_) return -1;
    int op;
    switch (lx_.t.type) {
      case TK_NE: return AR_BXOR;
      case '+': op = AR_ADD; break;
      case '-': op = AR_SUB; break;
      case '*': op = AR_MUL; break;
      case '/': op = AR_DIV; break;
      case '%': op = AR_MOD; break;
      case TK_IDIV: op = AR_IDIV; break;
      case '&': op = AR_BAND; break;
      case '|': op = AR_BOR; break;
      case TK_SHL: op = AR_SHL; break;
      case TK_SHR: op = AR_SHR; break;
      case TK_SAR: op = AR_SAR; break;
      case TK_CONCAT: op = 200; break;
      default: return -1;  // `^=` is left out, as in LuaJIT (it reads as xor elsewhere)
    }
    return lx_.raw_next_is('=') ? op : -1;
  }

  // `t op= v`: `t = t op v` with the object and the key of an indexed T evaluated once (each into a hidden slot, unless it is a
  // local or a constant, which is read again as LuaJIT reads its register again). The read of T comes before V, as in LuaJIT.
  Node* compound(Node* t, int op, int oline, int line) {
    if (!assignable(t)) lx_.error("syntax error", lx_.t.type);
    check_const_assign(t);
    if (lx_.t.type != TK_NE) lx_.skip_raw();  // the '='
    lx_.next();
    std::vector<Node*> pre;
    Node *rd, *wr;
    if (t->node_kind() == 2 || t->node_kind() == 3) {
      Node *o, *k;
      String* nm;
      n_split_indexed(t, &o, &k, &nm);
      Node *oR, *oW, *kR, *kW;
      twice(o, pre, line, &oR, &oW);
      if (nm) {
        kR = n_const(P(), line, Value::str(nm));
        kW = n_const(P(), line, Value::str(nm));
      } else {
        twice(k, pre, line, &kR, &kW);
      }
      rd = n_index(P(), t->line, oR, kR);
      wr = n_index(P(), t->line, oW, kW);
    } else {
      rd = n_reread(P(), t, true);
      wr = t;
    }
    Node* val = make_binary(op, rd, expr(), oline);
    val->compound = true;
    Node* st = n_assign(P(), line, std::vector<Node*>{wr}, std::vector<Node*>{val});
    if (pre.empty()) return st;
    pre.push_back(st);
    return n_block(P(), line, std::move(pre));
  }
  // Two nodes that give the value of N, evaluated once: N and a re-read of it, or two reads of a hidden slot N is bound to first.
  void twice(Node* n, std::vector<Node*>& pre, int line, Node** a, Node** b) {
    if (Node* r = n_reread(P(), n, false)) {
      *a = r;
      *b = n;
      return;
    }
    int sl = hidden_slot();
    std::string d = desc_of(n);
    pre.push_back(n_bind(P(), line, sl, n, false));
    *a = n_temp(P(), line, sl, d);
    *b = n_temp(P(), line, sl, d);
  }

  // A link of a safe navigation chain: E is evaluated into a hidden slot and tested for nil (GUARDS gets the test); the rest of
  // the chain reads the slot.
  Node* nav_link(Node* e, std::vector<Node*>& guards, int line) {
    int sl = hidden_slot();
    std::string d = desc_of(e);
    guards.push_back(n_bind(P(), line, sl, e, true));
    return n_temp(P(), line, sl, d);
  }
  // The value of a safe navigation chain that ends in a call keeps all the results of the call in a `local`, an assignment and the
  // list of a generic `for`, and only the first as an argument, a returned value or an item of a table constructor (LuaJIT 2.1's
  // VCALLNAV, which only its assign_adjust expands).
  std::vector<Node*> navcalls_;
  Node* one_nav(Node* e) {
    for (Node* n : navcalls_)
      if (n == e) return n_paren(P(), e->line, e);
    return e;
  }
  Node* guard_chain(const std::vector<Node*>& guards, int line) {
    Node* g = guards[0];
    for (std::size_t i = 1; i < guards.size(); ++i) g = n_and(P(), line, g, guards[i]);
    return g;
  }

  // ---- expressions ----
  std::vector<Node*> explist() {
    std::vector<Node*> out;
    out.push_back(expr());
    while (test_next(',')) out.push_back(expr());
    return out;
  }

  Node* primaryexp() {
    int line = lx_.t.line;
    switch (lx_.t.type) {
      case TK_NAME: {
        std::string n = lx_.t.text;
        lx_.next();
        return var_node(n, line);
      }
      case '(': {
        lx_.next();
        Node* e = expr();
        check_match(')', '(', line);
        return n_paren(P(), line, e);
      }
      default: lx_.error("unexpected symbol", lx_.t.type);
    }
  }

  // A primary expression and its suffixes. A `?.` (LuaJIT 3.0) before a suffix tests what comes before it: when that is nil, the
  // whole chain is nil (or, for a statement, which receives the tests in GOUT, the statement does nothing).
  // State::bind_globals: the reads `g.name` of the chunk, and the globals it assigns to (`g = v`, `g.x = v`, `function g.f()`).
  struct Bind {
    Node* read;
    Proto* proto;
    String* global;
    String* key;
    int line;
    std::string chunk;
  };
  std::vector<Bind> binds_;
  std::vector<String*> written_;
  void note_write(Node* target) {
    if (!S_.bind_globals) return;
    if (String* g = n_target_root(target)) written_.push_back(g);
  }
  // At the end of the chunk: each read of a field of a global table that the chunk does not write becomes the field's value now.
  void bind_globals() {
    Table* G = S_.globals;
    for (const Bind& b : binds_) {
      if (std::find(written_.begin(), written_.end(), b.global) != written_.end() || !b.read->slot) continue;
      Value gv = G->get_str(b.global);
      if (gv.t != T_TAB || gv.tab()->meta) continue;
      Value v = gv.tab()->get_str(b.key);
      if (v.is_nil())
        throw ParseError{b.chunk + ":" + std::to_string(b.line) + ": unknown field '" + std::string(b.key->view()) + "' in global '" +
                         std::string(b.global->view()) + "' (early binding)"};
      n_bind_const(*b.proto, b.read, v);
    }
  }
  void va_read(Node* obj, Node* read) {
    if (fs_->va && obj->target_kind() == 1 && obj->target_var() == fs_->va) fs_->va_reads.push_back(read);
  }
  // The declaration of the named vararg VA at the start of a body: its table, or nil when every read of it is `name[k]` or `name.n`
  // (they then read the frame's varargs: n_va_read).
  Node* va_decl(Proto& child, int line, VarInfo* va) {
    FuncState& fs = *fs_;
    bool elide = !va->captured && !fs.va_escape && fs.va_refs == static_cast<int>(fs.va_reads.size());
    for (Node* r : fs.va_reads)
      if (!r->slot || (r->node_kind() != 2 && r->node_kind() != 3)) elide = false;
    if (elide)
      for (Node* r : fs.va_reads) n_va_read(child, r, va->name);
    return n_localdecl(child, line, std::vector<VarInfo*>{va}, std::vector<Node*>{elide ? n_const(child, line, Value()) : n_vararg_pack(child, line)});
  }
  Node* suffixedexp(int fl = 0, std::vector<Node*>* gout = nullptr) {
    std::vector<Node*> guards;
    int line0 = lx_.t.line;
    Node* e = primaryexp();
    for (;;) {
      int line = lx_.t.line;
      bool nav = false;
      if (ext_ && !(fl & F_NONAV) && lx_.t.type == TK_NAV) {
        lx_.next();
        nav = true;
        e = nav_link(e, guards, line);
      }
      int tt = lx_.t.type;
      if (tt == '[') {
        lx_.next();
        Node* k = expr();
        check_next(']');
        Node* o = e;
        e = n_index(P(), line, e, k);
        va_read(o, e);
      } else if (tt == ':') {
        if (fl & F_NOCOLON) {  // the middle of `c ? a : b`: the ':' is the ternary's
          if (nav) lx_.error("unexpected symbol", ':');
          break;
        }
        lx_.next();
        std::string name = check_name();
        if (ext_ && !(fl & F_NONAV) && lx_.t.type == TK_NAV) {  // `obj:m?.(args)`: only the method is tested
          lx_.next();
          int s1 = hidden_slot();
          std::string d1 = desc_of(e);
          guards.push_back(n_bind(P(), line, s1, e, false));
          Node* m = n_index(P(), line, n_temp(P(), line, s1, d1), n_const(P(), line, Value::str(intern(name))));
          int s2 = hidden_slot();
          guards.push_back(n_bind(P(), line, s2, m, true));
          int aline = lx_.t.line;
          std::vector<Node*> args = callargs();
          args.insert(args.begin(), n_temp(P(), line, s1, d1));
          e = n_call(P(), aline, n_temp(P(), line, s2, "method '" + name + "'"), std::move(args));
        } else {
          int aline = lx_.t.line;
          std::vector<Node*> args = callargs();
          e = n_method(P(), aline, e, intern(name), std::move(args));
        }
      } else if (tt == '(' || tt == TK_STRING || tt == '{') {
        std::vector<Node*> args = callargs();
        e = n_call(P(), line, e, std::move(args));
      } else if (nav || tt == '.') {  // `a?.name` and `a.name`
        if (!nav) lx_.next();
        std::string key = check_name();
        Node* o = e;
        e = n_index(P(), line, e, n_const(P(), line, Value::str(intern(key))));
        if (!nav) va_read(o, e);
        if (!nav && S_.bind_globals) {
          if (String* g = n_global_name(o)) binds_.push_back(Bind{e, &P(), g, intern(key), line, lx_.chunk()});
        }
      } else {
        break;
      }
    }
    if (guards.empty()) return e;
    if (gout) {
      *gout = std::move(guards);
      return e;
    }
    // the value of the chain: nil when a link is nil; every result of a call at its end, as LuaJIT keeps them
    Node* c = n_cond(P(), line0, guard_chain(guards, line0), e, n_const(P(), line0, Value()), e->is_multi());
    if (e->is_multi()) navcalls_.push_back(c);
    return c;
  }

  std::vector<Node*> callargs() {
    std::vector<Node*> args;
    int line = lx_.t.line;
    switch (lx_.t.type) {
      case '(': {
        lx_.next();
        if (lx_.t.type != ')') args = explist();
        if (!args.empty()) args.back() = one_nav(args.back());
        check_match(')', '(', line);
        break;
      }
      case '{': args.push_back(tablecons()); break;
      case TK_STRING: {
        std::string s = lx_.t.text;
        lx_.next();
        args.push_back(n_const(P(), line, Value::str(intern(s))));
        break;
      }
      default: lx_.error("function arguments expected", lx_.t.type);
    }
    return args;
  }

  Node* tablecons() {
    int line = lx_.t.line;
    check_next('{');
    std::vector<TableItem> items;
    while (lx_.t.type != '}') {
      TableItem it{nullptr, nullptr};
      if (lx_.t.type == TK_NAME && lx_.peek().type == '=') {
        int kl = lx_.t.line;
        std::string key = lx_.t.text;
        lx_.next();
        lx_.next();  // '='
        it.key = n_const(P(), kl, Value::str(intern(key)));
        it.val = expr();
      } else if (lx_.t.type == '[') {
        lx_.next();
        it.key = expr();
        check_next(']');
        check_next('=');
        it.val = expr();
      } else {
        it.val = one_nav(expr());
      }
      items.push_back(it);
      if (!test_next(',') && !test_next(';')) break;
    }
    check_match('}', '{', line);
    return n_table(P(), line, std::move(items));
  }

  Node* simpleexp(int fl = 0) {
    int line = lx_.t.line;
    switch (lx_.t.type) {
      case TK_FLT:
      case TK_INT: {
        Value v = lx_.t.num;
        lx_.next();
        return n_const(P(), line, v);
      }
      case TK_STRING: {
        std::string s = lx_.t.text;
        lx_.next();
        return n_const(P(), line, Value::str(intern(s)));
      }
      case TK_NIL: lx_.next(); return n_const(P(), line, Value());
      case TK_TRUE: lx_.next(); return n_const(P(), line, Value::boolean(true));
      case TK_FALSE: lx_.next(); return n_const(P(), line, Value::boolean(false));
      case TK_DOTS:
        if (!fs_->proto->vararg) lx_.error("cannot use '...' outside a vararg function", TK_DOTS);
        lx_.next();
        return n_vararg(P(), line);
      case '{': return tablecons();
      case TK_FUNCTION:
        lx_.next();
        return body(false, line, "function <" + lx_.chunk() + ":" + std::to_string(line) + ">");
      case '|':
      case TK_OR2:  // `|a, b| -> a + b`, `|| -> 1`
        if (!ext_) return suffixedexp(fl);
        return shortfunc(line, fl);
      default:
        if (ext_ && !(fl & F_NORES) && lx_.t.type == TK_NAME && lx_.arrow_follows()) return shortfunc(line, fl);  // `x -> x * 2`
        return suffixedexp(fl);
    }
  }

  // Binary operator priorities: left, right.
  struct Prio {
    int left, right;
  };
  static bool binop_prio(int tok, Prio* p, int* op) {
    switch (tok) {
      case '+': *p = {10, 10}; *op = AR_ADD; return true;
      case '-': *p = {10, 10}; *op = AR_SUB; return true;
      case '*': *p = {11, 11}; *op = AR_MUL; return true;
      case '%': *p = {11, 11}; *op = AR_MOD; return true;
      case '^': *p = {14, 13}; *op = AR_POW; return true;
      case '/': *p = {11, 11}; *op = AR_DIV; return true;
      case TK_IDIV: *p = {11, 11}; *op = AR_IDIV; return true;
      case '&': *p = {6, 6}; *op = AR_BAND; return true;
      case '|': *p = {4, 4}; *op = AR_BOR; return true;
      case '~': *p = {5, 5}; *op = AR_BXOR; return true;
      case TK_SHL: *p = {7, 7}; *op = AR_SHL; return true;
      case TK_SHR: *p = {7, 7}; *op = AR_SHR; return true;
      case TK_CONCAT: *p = {9, 8}; *op = 200; return true;
      case TK_EQ: *p = {3, 3}; *op = 300 + CMP_EQ; return true;
      case TK_NE: *p = {3, 3}; *op = 300 + CMP_NE; return true;
      case '<': *p = {3, 3}; *op = 300 + CMP_LT; return true;
      case TK_LE: *p = {3, 3}; *op = 300 + CMP_LE; return true;
      case '>': *p = {3, 3}; *op = 300 + CMP_GT; return true;
      case TK_GE: *p = {3, 3}; *op = 300 + CMP_GE; return true;
      case TK_AND: *p = {2, 2}; *op = 400; return true;
      case TK_OR: *p = {1, 1}; *op = 401; return true;
      // the LuaJIT 3.0 operators (the lexer makes these tokens only with State::ext_syntax)
      case TK_AND2: *p = {2, 2}; *op = 400; return true;
      case TK_OR2: *p = {1, 1}; *op = 401; return true;
      case TK_NE2: *p = {3, 3}; *op = 300 + CMP_NE; return true;
      case TK_COAL: *p = {1, 1}; *op = 402; return true;
      case TK_SAR: *p = {7, 7}; *op = AR_SAR; return true;
      default: return false;
    }
  }
  static const int kUnaryPrio = 12;

  // An expression; with the LuaJIT 3.0 syntax, `c ? a : b` (right-associative, below every binary operator). Its middle part
  // cannot end in a method call without parentheses: the ':' is the ternary's.
  Node* expr(int fl = 0) {
    Node* e = subexpr(0, fl);
    if (ext_ && lx_.t.type == '?') {
      Level lv(*this);
      int line = lx_.t.line;
      lx_.next();
      Node* a = expr(F_NOCOLON);
      check_next(':');
      Node* b = expr();
      if (e->node_kind() == 1) return e->expkind() == 1 ? a : b;  // a constant condition chooses at compile time
      return n_cond(P(), line, e, a, b, false);
    }
    return e;
  }

  Node* subexpr(int limit, int fl = 0) {
    Level lv(*this);
    Node* left;
    int line = lx_.t.line;
    int ut = lx_.t.type;
    if (ut == TK_NOT || ut == '-' || ut == '~' || ut == '#' || (ext_ && ut == '!')) {
      lx_.next();
      Node* operand = subexpr(kUnaryPrio, fl);
      left = make_unary(ut == '!' ? TK_NOT : ut, operand, line);
    } else {
      left = simpleexp(fl);
    }
    Prio pr;
    int op;
    while (binop_prio(lx_.t.type, &pr, &op) && pr.left > limit) {
      int oline = lx_.t.line;
      lx_.next();
      Node* right = subexpr(pr.right, fl);
      left = make_binary(op, left, right, oline);
    }
    return left;
  }

  Node* make_unary(int tok, Node* operand, int line) {
    Value v, folded;
    if (tok == '-') {
      if (operand->const_number(&v) && fold_arith(AR_UNM, v, v, &folded)) return n_const(P(), line, folded);
      return n_unary(P(), line, AR_UNM, operand);
    }
    if (tok == '~') {
      if (operand->const_number(&v) && fold_arith(AR_BNOT, v, v, &folded)) return n_const(P(), line, folded);
      return n_unary(P(), line, AR_BNOT, operand);
    }
    if (tok == '#') return n_unary(P(), line, OPX_LEN, operand);
    if (operand->node_kind() == 1) return n_const(P(), line, Value::boolean(operand->expkind() == 2));  // not <constant>
    return n_unary(P(), line, OPX_NOT, operand);
  }

  Node* make_binary(int op, Node* l, Node* r, int line) {
    if (op == 400) return n_and(P(), line, l, r);
    if (op == 401) return n_or(P(), line, l, r);
    if (op == 402) return n_coalesce(P(), line, l, r);
    if (op == 200) {  // a .. b .. c is one concatenation of three operands (right associative)
      std::vector<Node*> parts;
      parts.push_back(l);
      if (r->concat_parts(&parts)) {
      } else {
        parts.push_back(r);
      }
      return n_concat(P(), line, std::move(parts));
    }
    if (op >= 300) return n_compare(P(), line, op - 300, l, r);
    Value a, b, folded;
    if (l->const_number(&a) && r->const_number(&b) && fold_arith(op, a, b, &folded)) return n_const(P(), line, folded);
    bool zero = r->const_number(&b) && b.t == T_INT && b.i == 0;
    if (!zero && r->target_kind() == 1) zero = r->target_var()->int_zero;
    if (!zero && r->target_kind() == 2) zero = P().upvals[static_cast<std::size_t>(r->upval_index())].int_zero;
    if (op == AR_SUB && zero) {
      // Lua's compiler codes a subtraction of a small integer constant as an addition of its negation (lcode.c, finishbinexpneg).
      // That differs for zero only: `x - 0` is `x + 0`, so -0.0 gives 0.0 there, and -0.0 with a zero that is not a constant.
      // A <const> local that the compiler holds as the constant 0 counts: the node then adds the constant, not the local.
      if (r->target_kind() != 0) r = n_const(P(), line, Value::integer(0));
      Node* n = n_arith(P(), line, AR_ADD, l, r);
      n->sub_zero = true;
      return n;
    }
    return n_arith(P(), line, op, l, r);
  }

  // ---- functions ----
  // A parameter list up to CLOSE (not taken): names, then `...`, or with the LuaJIT 3.0 syntax `...name`, whose local is
  // returned (declared, not yet active).
  VarInfo* parlist(std::vector<VarInfo*>& params, Proto* child, int close) {
    if (lx_.t.type == close) return nullptr;
    do {
      if (lx_.t.type == TK_NAME) {
        VarInfo* v = new_local(check_name());
        activate(v);
        params.push_back(v);
      } else if (lx_.t.type == TK_DOTS) {
        lx_.next();
        child->vararg = true;
        if (ext_ && lx_.t.type == TK_NAME) {
          VarInfo* va = new_local(check_name());
          va->is_const = true;
          return va;
        }
        if (S_.lua51) return new_local("arg");  // 5.1's table of the extra arguments
        break;
      } else {
        lx_.error("<name> or '...' expected", lx_.t.type);
      }
    } while (test_next(','));
    return nullptr;
  }

  Proto* begin_function(FuncState& fs, int line, const std::string& name) {
    fs.parent = fs_;
    Proto* child = new Proto();
    child->chunk = lx_.chunk();
    child->name = name;
    child->linedefined = line;
    fs.proto = child;
    fs_->proto->children.push_back(child);  // owned by the parent from here on
    fs_ = &fs;
    return child;
  }

  Node* body(bool is_method, int line, const std::string& name) {
    FuncState fs;
    Proto* child = begin_function(fs, line, name);
    std::vector<VarInfo*> params;
    try {
      if (is_method) {
        VarInfo* s = new_local("self");
        activate(s);
        params.push_back(s);
      }
      check_next('(');
      VarInfo* va = parlist(params, child, ')');
      fs.va = va;
      check_next(')');
      child->nparams = static_cast<int>(params.size());
      int bl = lx_.t.line;
      if (va) activate(va);
      std::vector<Node*> stmts = statlist();
      if (va) stmts.insert(stmts.begin(), va_decl(*child, bl, va));
      Node* bodynode = n_block(*child, bl, std::move(stmts));
      check_match(TK_END, TK_FUNCTION, line);
      finish_function(fs, bodynode);
      for (VarInfo* p : params)
        if (p->captured) child->captured_params.push_back(p->slot);
    } catch (...) {
      fs_ = fs.parent;
      throw;
    }
    fs_ = fs.parent;
    return n_function(P(), line, child);
  }

  // A short function of LuaJIT 3.0: `x -> e`, `|a, b| -> e`, `|| -> e`, `|...| -> do ... end`. The body `-> e` is `return e`
  // (one expression: `f(x -> x, 2)` passes two arguments).
  Node* shortfunc(int line, int fl) {
    FuncState fs;
    Proto* child = begin_function(fs, line, "function <" + lx_.chunk() + ":" + std::to_string(line) + ">");
    std::vector<VarInfo*> params;
    try {
      VarInfo* va = nullptr;
      if (lx_.t.type == TK_NAME) {
        VarInfo* v = new_local(check_name());
        activate(v);
        params.push_back(v);
      } else if (!test_next(TK_OR2)) {
        check_next('|');
        va = parlist(params, child, '|');
        fs.va = va;
        check_next('|');
      }
      check_next(TK_ARROW);
      child->nparams = static_cast<int>(params.size());
      if (va) activate(va);
      int bl = lx_.t.line;
      std::vector<Node*> stmts;
      if (lx_.t.type == TK_DO) {
        lx_.next();
        stmts = statlist();
        check_match(TK_END, TK_DO, bl);
      } else {
        Node* e = expr(fl & F_NOCOLON);
        stmts.push_back(n_return(*child, bl, std::vector<Node*>{e}));
      }
      if (va) stmts.insert(stmts.begin(), va_decl(*child, bl, va));
      finish_function(fs, n_block(*child, bl, std::move(stmts)));
      for (VarInfo* p : params)
        if (p->captured) child->captured_params.push_back(p->slot);
    } catch (...) {
      fs_ = fs.parent;
      throw;
    }
    fs_ = fs.parent;
    return n_function(P(), line, child);
  }

  void finish_function(FuncState& fs, Node* bodynode) {
    Proto* p = fs.proto;
    p->body = bodynode;
    p->chunk = lx_.chunk();  // after a line directive `# 1 "name"`, the name in force at the end (LuaJIT 2.1 does the same)
    p->nslots = fs.maxslots;
    for (Node* n : p->patchables) n->patch();
    p->patchables.clear();
  }
};

}  // namespace

Proto* parse_chunk(State& S, std::string_view code, const std::string& chunkname, std::string* err) {
  try {
    Parser p(S, code, chunkname);
    return p.parse_main();
  } catch (const ParseError& e) {
    if (err) *err = e.msg;
    return nullptr;
  }
}

}  // namespace nfcast
