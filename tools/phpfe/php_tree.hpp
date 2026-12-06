// The syntax tree of the PHP front end: php-ast's tree (PHP's own parser, AST version 90) as printed by
// php_ast_dump.php and read here (docs/notes/php-pathb.md). A node keeps its kind (without AST_), its flag names, its
// line and its children by key (a name, or the index in a list).
#ifndef NFCXX_PHP_TREE_HPP
#define NFCXX_PHP_TREE_HPP

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace php {

// A construct outside the subset: `refused: WHAT (line N)`, exit status 3.
struct Refused : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void refuse(const std::string &what, int line);

struct Node;

struct Value {
  enum Kind { Null, Int, Float, Str, Node_ } k = Null;
  long long i = 0;
  double d = 0;
  std::string s;
  std::shared_ptr<Node> n;
  bool is_null() const { return k == Null; }
  bool is_node() const { return k == Node_; }
};

struct Node {
  std::string kind;                 // BINARY_OP
  std::vector<std::string> flags;   // BINARY_ADD; MODIFIER_PUBLIC, MODIFIER_STATIC
  int line = 0;
  std::vector<std::pair<std::string, Value>> kids;

  bool is(const char *k) const { return kind == k; }
  bool flag(const char *f) const {
    for (const std::string &x : flags)
      if (x == f) return true;
    return false;
  }
  std::string flag_text() const { return flags.empty() ? std::string() : flags.front(); }
  // The child KEY (a null Value when absent).
  const Value &get(const char *key) const;
  // The child KEY when it is a node, else nullptr.
  const Node *node(const char *key) const;
  // The child KEY as a string (a name); refuses when it is not one (a dynamic name such as $$x).
  const std::string &str(const char *key) const;
  // The children of a list node, in order.
  std::vector<const Value *> list() const;
};

// Reads the text of php_ast_dump.php.
std::shared_ptr<Node> read_tree(const std::string &text);
// Reads every value of TEXT, in order (php_ast_dump.php --check).
std::vector<Value> read_values(const std::string &text);

}  // namespace php

#endif  // NFCXX_PHP_TREE_HPP
