// nfcast-tjs lexer (M1): C++17 port of rpg-maker-clone/scripts/tjs2/tjs_lexer.rb.
#include "nfcast_tjs_lex.hpp"

#include <cctype>
#include <string>
#include <string_view>

namespace nfcast {
namespace tjs {

static const char* KEYWORDS[] = {
  "var","if","else","while","do","for","in","of","return","function","new",
  "break","continue","switch","case","default","throw","try","catch","finally",
  "typeof","instanceof","delete","void","this","true","false","null","undefined",
  "const","let","class","extends","property","incontextof","super","invalidate",
};
static const int NKEYWORDS = sizeof(KEYWORDS)/sizeof(KEYWORDS[0]);

bool TjsLexer::is_keyword(const std::string& w) {
  for (int i = 0; i < NKEYWORDS; i++)
    if (w == KEYWORDS[i]) return true;
  return false;
}

static const char* OPS[] = {
  "===", "!==", "==", "!=", "<=", ">=", "&&", "||", "??", "++", "--",
  "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "**", "?.",
  "+", "-", "*", "/", "%", "=", "<", ">", "!", "&", "|", "^", "~", "?", ":",
  "(", ")", "{", "}", "[", "]", ";", ",", ".", "=>",
};
static const int NOPS = sizeof(OPS)/sizeof(OPS[0]);

TjsLexer::TjsLexer(std::string_view s) {
  // normalize CRLF/CR -> LF
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); i++) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i+1] == '\n') continue;
    if (s[i] == '\r') out.push_back('\n');
    else out.push_back(s[i]);
  }
  src = out;
}

void TjsLexer::run() {
  while (!eof()) {
    char c = cur();
    if (c == '\n') { line++; pos++; }
    else if (c == ' ' || c == '\t') { pos++; }
    else if (c == '/' && peek(1) == '/') { scan_comment(); }
    else if (c == '/' && peek(1) == '*') { scan_comment(); }
    else if (c == '/' && regex_context() && regex_closing_on_line()) { scan_regex(); }
    else if (c == '"' || c == '\'') { scan_string(c); }
    else if (std::isalpha((unsigned char)c) || c == '_' || c == '$') { scan_ident(); }
    else if (std::isdigit((unsigned char)c) || (c == '.' && pos+1 < src.size() && std::isdigit((unsigned char)src[pos+1]))) { scan_number(); }
    else { scan_operator_or_unknown(); }
  }
}

void TjsLexer::scan_comment() {
  if (peek(1) == '/') {
    pos += 2;
    while (!eof() && cur() != '\n') pos++;
  } else {
    pos += 2; // /*
    while (!eof()) {
      if (cur() == '*' && peek(1) == '/') { pos += 2; break; }
      if (cur() == '\n') line++;
      pos++;
    }
  }
}

void TjsLexer::scan_string(char quote) {
  int start_line = line;
  pos++; // opening quote
  std::string buf;
  bool closed = false;
  while (!eof()) {
    char c = cur();
    if (c == quote) { pos++; closed = true; break; }
    if (c == '\n') break;
    if (c == '\\') {
      pos++;
      if (eof()) break;
      char e = cur();
      pos++;
      switch (e) {
        case 'n': buf.push_back('\n'); break;
        case 'r': buf.push_back('\r'); break;
        case 't': buf.push_back('\t'); break;
        case 'b': buf.push_back('\b'); break;
        case 'f': buf.push_back('\f'); break;
        case 'v': buf.push_back('\v'); break;
        case '0': buf.push_back('\0'); break;
        case '\\': buf.push_back('\\'); break;
        case '\'': buf.push_back('\''); break;
        case '"': buf.push_back('"'); break;
        case 'x': {
          // hex escape 2 digits
          std::string hex = src.substr(pos, 2);
          if (hex.size() == 2 && isxdigit((unsigned char)hex[0]) && isxdigit((unsigned char)hex[1])) {
            buf.push_back((char)std::stoi(hex, nullptr, 16));
            pos += 2;
          } else {
            buf.push_back('x');
          }
          break;
        }
        case 'u': {
          std::string hex = src.substr(pos, 4);
          if (hex.size() == 4) {
            bool ok = true;
            for (char ch : hex) if (!isxdigit((unsigned char)ch)) { ok = false; break; }
            if (ok) {
              unsigned int cp = std::stoul(hex, nullptr, 16);
              // encode as UTF-8
              if (cp < 0x80) buf.push_back((char)cp);
              else if (cp < 0x800) { buf.push_back((char)(0xC0 | (cp >> 6))); buf.push_back((char)(0x80 | (cp & 0x3F))); }
              else { buf.push_back((char)(0xE0 | (cp >> 12))); buf.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); buf.push_back((char)(0x80 | (cp & 0x3F))); }
              pos += 4;
            } else {
              buf.push_back('u');
            }
          } else {
            buf.push_back('u');
          }
          break;
        }
        default: buf.push_back(e); break;
      }
    } else {
      buf.push_back(c);
      pos++;
    }
  }
  (void)closed;
  Token tok;
  tok.kind = TK_STRING;
  tok.value = buf;
  tok.line = start_line;
  tokens.push_back(tok);
}

void TjsLexer::scan_ident() {
  int start_line = line;
  std::size_t start = pos;
  while (!eof() && (std::isalnum((unsigned char)cur()) || cur() == '_' || cur() == '$')) pos++;
  std::string word = src.substr(start, pos - start);
  Token tok;
  tok.line = start_line;
  if (is_keyword(word)) {
    tok.kind = TK_KEYWORD;
    tok.value = word;
  } else {
    tok.kind = TK_IDENT;
    tok.value = word;
  }
  tokens.push_back(tok);
}

void TjsLexer::scan_number() {
  int start_line = line;
  std::size_t start = pos;
  bool is_float = false;
  if (cur() == '0' && pos + 2 < src.size() && (src[pos+1] == 'x' || src[pos+1] == 'X') && isxdigit((unsigned char)src[pos+2])) {
    pos += 2;
    std::size_t hstart = pos;
    while (!eof() && isxdigit((unsigned char)cur())) pos++;
    std::string hex = src.substr(hstart, pos - hstart);
    Token tok;
    tok.kind = TK_NUMBER;
    tok.num = (double)std::stoll(hex, nullptr, 16);
    tok.is_int = true;
    tok.line = start_line;
    tokens.push_back(tok);
    return;
  }
  if (cur() >= '0' && cur() <= '9') {
    while (!eof() && cur() >= '0' && cur() <= '9') pos++;
  }
  if (cur() == '.' && pos + 1 < src.size() && (src[pos+1] >= '0' && src[pos+1] <= '9')) {
    is_float = true;
    pos++;
    while (!eof() && cur() >= '0' && cur() <= '9') pos++;
  }
  if (cur() == 'e' || cur() == 'E') {
    std::size_t save = pos;
    pos++;
    if (cur() == '+' || cur() == '-') pos++;
    if (!eof() && cur() >= '0' && cur() <= '9') {
      is_float = true;
      while (!eof() && cur() >= '0' && cur() <= '9') pos++;
    } else {
      pos = save;
    }
  }
  std::string text = src.substr(start, pos - start);
  Token tok;
  tok.kind = TK_NUMBER;
  tok.line = start_line;
  if (is_float) {
    tok.num = std::stod(text);
    tok.is_int = false;
  } else {
    tok.num = (double)std::stoll(text, nullptr, 10);
    tok.is_int = true;
  }
  tokens.push_back(tok);
}

void TjsLexer::scan_operator_or_unknown() {
  int start_line = line;
  for (int len = 3; len >= 1; len--) {
    if ((std::size_t)len > src.size() - pos) continue;
    std::string cand = src.substr(pos, len);
    bool found = false;
    for (int i = 0; i < NOPS; i++) {
      if (cand == OPS[i]) { found = true; break; }
    }
    if (found) {
      pos += len;
      Token tok;
      tok.kind = TK_OP;
      tok.value = cand;
      tok.line = start_line;
      tokens.push_back(tok);
      return;
    }
  }
  // unknown
  Token tok;
  tok.kind = TK_UNKNOWN;
  tok.value = std::string(1, cur());
  tok.line = start_line;
  pos++;
  tokens.push_back(tok);
}

bool TjsLexer::regex_context() const {
  if (tokens.empty()) return true;
  const Token& t = tokens.back();
  if (t.kind == TK_NUMBER || t.kind == TK_STRING || t.kind == TK_REGEX || t.kind == TK_IDENT) return false;
  if (t.kind == TK_KEYWORD) {
    if (t.value == "true" || t.value == "false" || t.value == "null" ||
        t.value == "undefined" || t.value == "this" || t.value == "void")
      return false;
    return true;
  }
  if (t.kind == TK_OP) {
    if (t.value == ")" || t.value == "]" || t.value == "}" || t.value == "++" || t.value == "--")
      return false;
    return true;
  }
  return true;
}

bool TjsLexer::regex_closing_on_line() const {
  std::size_t i = pos + 1;
  bool in_class = false;
  while (i < src.size()) {
    char ch = src[i];
    if (ch == '\n') break;
    if (ch == '\\') { i += 2; continue; }
    if (ch == '[') in_class = true;
    else if (ch == ']') in_class = false;
    else if (ch == '/' && !in_class) return true;
    i++;
  }
  return false;
}

void TjsLexer::scan_regex() {
  int start_line = line;
  pos++; // consume opening /
  std::string buf;
  bool in_class = false;
  while (!eof()) {
    char ch = cur();
    if (ch == '\n') break;
    if (ch == '\\') {
      buf.push_back(ch);
      pos++;
      if (!eof()) { buf.push_back(cur()); pos++; }
      continue;
    }
    if (ch == '[') { in_class = true; buf.push_back(ch); pos++; }
    else if (ch == ']') { in_class = false; buf.push_back(ch); pos++; }
    else if (ch == '/' && !in_class) { pos++; break; }
    else { buf.push_back(ch); pos++; }
  }
  std::string flags;
  while (!eof() && std::isalpha((unsigned char)cur())) {
    flags.push_back(cur());
    pos++;
  }
  Token tok;
  tok.kind = TK_REGEX;
  tok.value = buf;
  tok.flags = flags;
  tok.line = start_line;
  tokens.push_back(tok);
}

std::vector<Token> tokenize(std::string_view src) {
  TjsLexer L(src);
  L.run();
  return L.tokens;
}

} // namespace tjs
} // namespace nfcast
