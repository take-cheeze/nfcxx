#ifndef EDG_TIDY_YAML_H
#define EDG_TIDY_YAML_H

/* The YAML that .clang-tidy, --config and --line-filter (JSON) use: block and
   flow collections, quoted, plain and block scalars. No anchors or tags. */

#include <string>
#include <utility>
#include <vector>

namespace edgtidy {
namespace yaml {

struct Node {
  enum Kind { Null, Scalar, Seq, Map };
  Kind kind = Null;
  std::string value;
  std::vector<Node> items;
  std::vector<std::pair<std::string, Node>> entries;

  const Node *get(const std::string &key) const {
    for (const auto &e : entries) {
      if (e.first == key) return &e.second;
    }
    return nullptr;
  }
};

class Parser {
 public:
  explicit Parser(const std::string &text) : s_(text) {}

  bool parse(Node &out) {
    skip_blank();
    if (s_.compare(p_, 3, "---") == 0) {
      p_ += 3;
      skip_blank();
    }
    if (!at_end()) out = block(column());
    skip_blank();
    if (s_.compare(p_, 3, "...") == 0) p_ = s_.size();
    return ok_ && at_end();
  }

 private:
  const std::string &s_;
  size_t p_ = 0;
  bool ok_ = true;

  bool at_end() const { return p_ >= s_.size(); }
  char peek(size_t n = 0) const { return p_ + n < s_.size() ? s_[p_ + n] : '\0'; }
  static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0'; }
  int column() const {
    const size_t nl = p_ == 0 ? std::string::npos : s_.rfind('\n', p_ - 1);
    return static_cast<int>(nl == std::string::npos ? p_ : p_ - nl - 1);
  }
  void skip_inline() {
    while (peek() == ' ' || peek() == '\t' || peek() == '\r') ++p_;
    if (peek() == '#') {
      while (!at_end() && peek() != '\n') ++p_;
    }
  }
  void skip_blank() {
    for (;;) {
      skip_inline();
      if (peek() != '\n') return;
      ++p_;
    }
  }
  bool at_doc_marker() const {
    return column() == 0 && (s_.compare(p_, 3, "...") == 0 || s_.compare(p_, 3, "---") == 0);
  }
  bool at_dash() const { return peek() == '-' && is_space(peek(1)); }

  std::string quoted() {
    const char q = s_[p_++];
    std::string out;
    while (!at_end()) {
      char c = s_[p_++];
      if (c == q) {
        if (q == '\'' && peek() == '\'') {
          out += '\'';
          ++p_;
          continue;
        }
        return out;
      }
      if (c == '\n') { /* folded: one break is a space */
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r')) out.pop_back();
        while (peek() == ' ' || peek() == '\t') ++p_;
        out += ' ';
        continue;
      }
      if (c == '\\' && q == '"' && !at_end()) {
        char e = s_[p_++];
        if (e == 'n') out += '\n';
        else if (e == 't') out += '\t';
        else if (e == 'r') out += '\r';
        else if (e == '\n') { while (peek() == ' ' || peek() == '\t') ++p_; }
        else out += e;
        continue;
      }
      out += c;
    }
    ok_ = false;
    return out;
  }

  std::string plain(bool flow) {
    std::string out;
    while (!at_end()) {
      const char c = peek();
      if (c == '\n' || c == '\r') break;
      if (c == '#' && (p_ == 0 || is_space(s_[p_ - 1]))) break;
      if (c == ':' && (is_space(peek(1)) || (flow && (peek(1) == ',' || peek(1) == '}')))) break;
      if (flow && (c == ',' || c == ']' || c == '}')) break;
      out += c;
      ++p_;
    }
    while (!out.empty() && is_space(out.back())) out.pop_back();
    return out;
  }

  static Node scalar(const std::string &v) {
    Node n;
    n.kind = Node::Scalar;
    n.value = v;
    return n;
  }

  Node flow() {
    Node n;
    const bool map = peek() == '{';
    n.kind = map ? Node::Map : Node::Seq;
    const char close = map ? '}' : ']';
    ++p_;
    while (ok_) {
      skip_blank();
      if (peek() == close) {
        ++p_;
        return n;
      }
      if (at_end()) break;
      const size_t before = p_;
      Node item;
      if (peek() == '{' || peek() == '[') item = flow();
      else if (peek() == '"' || peek() == '\'') item = scalar(quoted());
      else item = scalar(plain(true));
      skip_blank();
      if (map) {
        Node v;
        if (peek() == ':') {
          ++p_;
          skip_blank();
          if (peek() == '{' || peek() == '[') v = flow();
          else if (peek() == '"' || peek() == '\'') v = scalar(quoted());
          else v = scalar(plain(true));
          skip_blank();
        }
        n.entries.emplace_back(item.value, v);
      } else {
        n.items.push_back(item);
      }
      if (peek() == ',') ++p_;
      else if (peek() != close || p_ == before) break;
    }
    ok_ = false;
    return n;
  }

  Node block_scalar(int parent_indent) {
    const bool folded = peek() == '>';
    ++p_;
    bool strip = peek() == '-';
    while (!at_end() && peek() != '\n') ++p_;
    std::string out;
    int indent = -1;
    while (!at_end()) {
      size_t q = p_ + 1;
      while (q < s_.size() && s_[q] == ' ') ++q;
      const int col = static_cast<int>(q - p_ - 1);
      const bool blank = q >= s_.size() || s_[q] == '\n' || s_[q] == '\r';
      if (!blank && (col <= parent_indent || (indent >= 0 && col < indent))) break;
      if (!blank && indent < 0) indent = col;
      size_t end = s_.find('\n', q);
      if (end == std::string::npos) end = s_.size();
      std::string line = blank ? std::string() : s_.substr(p_ + 1 + indent, end - (p_ + 1 + indent));
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (!out.empty()) out += folded && !line.empty() && out.back() != '\n' ? " " : "\n";
      out += line;
      p_ = end;
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    if (!strip) out += '\n';
    return scalar(out);
  }

  /* The value after `key:` or `- `, whose container is at column `indent`. */
  Node value(int indent, bool in_map) {
    skip_inline();
    if (peek() == '\n' || at_end()) {
      skip_blank();
      if (!at_end() && !at_doc_marker() &&
          (column() > indent || (in_map && column() == indent && at_dash()))) {
        return block(column());
      }
      return Node();
    }
    if (peek() == '|' || peek() == '>') return block_scalar(indent);
    if (!in_map) return block(column());
    if (peek() == '{' || peek() == '[') return flow();
    if (peek() == '"' || peek() == '\'') return scalar(quoted());
    std::string v = plain(false);
    for (;;) { /* a plain scalar continues on deeper lines */
      const size_t save = p_;
      skip_blank();
      if (at_end() || column() <= indent) {
        p_ = save;
        break;
      }
      const std::string more = plain(false);
      if (more.empty() || peek() == ':') {
        ok_ = false;
        break;
      }
      v += " " + more;
    }
    if (v == "~" || v == "null") return Node();
    return scalar(v);
  }

  Node block(int indent) {
    Node n;
    if (peek() == '{' || peek() == '[') return flow();
    if (at_dash()) {
      n.kind = Node::Seq;
      while (ok_ && !at_end() && column() == indent && at_dash()) {
        ++p_;
        n.items.push_back(value(indent, false));
        skip_blank();
      }
      return n;
    }
    while (ok_ && !at_end() && column() == indent && !at_doc_marker()) {
      const bool q = peek() == '"' || peek() == '\'';
      const std::string key = q ? quoted() : plain(false);
      skip_inline();
      if (peek() != ':') {
        if (n.kind == Node::Null) return scalar(key);
        ok_ = false;
        break;
      }
      ++p_;
      n.kind = Node::Map;
      n.entries.emplace_back(key, value(indent, true));
      skip_blank();
    }
    if (ok_ && !at_end() && column() > indent) ok_ = false;
    return n;
  }
};

inline bool parse(const std::string &text, Node &out) { return Parser(text).parse(out); }

}  // namespace yaml
}  // namespace edgtidy

#endif  // EDG_TIDY_YAML_H
