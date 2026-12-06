// The reader of php_ast_dump.php's format (php_tree.hpp).
#include "php_tree.hpp"

#include <cstdint>
#include <cstring>

namespace php {

void refuse(const std::string &what, int line) {
  throw Refused("refused: " + what + " (line " + std::to_string(line) + ")");
}

namespace {

const Value kNull;

class Reader {
 public:
  explicit Reader(const std::string &t) : t_(t) {}

  Value value() {
    skip();
    if (p_ >= t_.size()) bad("unexpected end");
    char c = t_[p_];
    Value v;
    if (c == '~') {
      ++p_;
      return v;
    }
    if (c == '#') {
      ++p_;
      v.k = Value::Int;
      v.i = std::stoll(word());
      return v;
    }
    if (c == '%') {
      ++p_;
      std::string h = word();
      if (h.size() != 16) bad("bad float");
      std::uint64_t bits = std::stoull(h, nullptr, 16);
      v.k = Value::Float;
      std::memcpy(&v.d, &bits, sizeof v.d);
      return v;
    }
    if (c == '\'') {
      ++p_;
      std::size_t colon = t_.find(':', p_);
      if (colon == std::string::npos) bad("bad string");
      std::size_t len = std::stoull(t_.substr(p_, colon - p_));
      p_ = colon + 1;
      if (p_ + len > t_.size()) bad("string past the end");
      v.k = Value::Str;
      v.s = t_.substr(p_, len);
      p_ += len;
      return v;
    }
    if (c == '(') {
      ++p_;
      auto n = std::make_shared<Node>();
      n->kind = word();
      std::string fl = word();
      if (fl != "-") {
        std::size_t s = 0;
        for (;;) {
          std::size_t b = fl.find('|', s);
          n->flags.push_back(fl.substr(s, b == std::string::npos ? std::string::npos : b - s));
          if (b == std::string::npos) break;
          s = b + 1;
        }
      }
      n->line = std::stoi(word());
      for (;;) {
        skip();
        if (p_ >= t_.size()) bad("unterminated node");
        if (t_[p_] == ')') {
          ++p_;
          break;
        }
        std::string key = word();
        n->kids.emplace_back(key, value());
      }
      v.k = Value::Node_;
      v.n = n;
      return v;
    }
    bad(std::string("unexpected '") + c + "'");
  }
  bool at_end() {
    skip();
    return p_ >= t_.size();
  }

 private:
  const std::string &t_;
  std::size_t p_ = 0;

  [[noreturn]] void bad(const std::string &what) {
    throw std::runtime_error("bad tree text at byte " + std::to_string(p_) + ": " + what);
  }
  void skip() {
    while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\n')) ++p_;
  }
  std::string word() {
    skip();
    std::size_t s = p_;
    while (p_ < t_.size() && t_[p_] != ' ' && t_[p_] != '\n' && t_[p_] != ')') ++p_;
    if (s == p_) bad("expected a word");
    return t_.substr(s, p_ - s);
  }
};

}  // namespace

const Value &Node::get(const char *key) const {
  for (const auto &kv : kids)
    if (kv.first == key) return kv.second;
  return kNull;
}

const Node *Node::node(const char *key) const {
  const Value &v = get(key);
  return v.is_node() ? v.n.get() : nullptr;
}

const std::string &Node::str(const char *key) const {
  const Value &v = get(key);
  if (v.k != Value::Str) refuse("a dynamic name (" + kind + ")", line);
  return v.s;
}

std::vector<const Value *> Node::list() const {
  std::vector<const Value *> out;
  for (const auto &kv : kids) out.push_back(&kv.second);
  return out;
}

std::shared_ptr<Node> read_tree(const std::string &text) {
  Reader r(text);
  Value v = r.value();
  if (!v.is_node()) throw std::runtime_error("the tree is not a node");
  return v.n;
}

std::vector<Value> read_values(const std::string &text) {
  Reader r(text);
  std::vector<Value> out;
  while (!r.at_end()) out.push_back(r.value());
  return out;
}

}  // namespace php
