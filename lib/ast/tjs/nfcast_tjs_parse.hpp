// nfcast-tjs parser (M2): recursive-descent parser, port of tjs_parser.rb.
#pragma once
#include "nfcast_tjs_lex.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nfcast {
namespace tjs {

// AST node kinds (mirror the host-CRuby node shapes in tjs_parser.rb).
enum NK {
  N_PROGRAM = 0,
  N_BLOCK,
  N_VAR,
  N_EXPR_STMT,
  N_IF,
  N_WHILE,
  N_DO_WHILE,
  N_FOR,
  N_FOR_IN,
  N_FOR_OF,
  N_RETURN,
  N_BREAK,
  N_CONTINUE,
  N_FUNCTION,
  N_SWITCH,
  N_CLASS,
  N_TRY,
  N_INVALIDATE,
  N_PROPERTY,
  N_CATCH,
  N_FINALLY,
  N_THROW,
  N_CASE,
  N_DEFAULT,
  N_LITERAL,
  N_REF,
  N_THIS,
  N_SUPER,
  N_ARRAY,
  N_OBJECT,
  N_DICTIONARY,
  N_MEMBER,
  N_INDEX,
  N_CALL,
  N_OPT_CHAIN,
  N_NEW,
  N_BINOP,
  N_TERNARY,
  N_UNARY,
  N_POSTFIX,
  N_ASSIGN,
  N_REGEX,
  N_UNKNOWN_EXPR,
  N_SKIP_STMT,
  N_ERROR_STMT,
};

struct Node {
  NK k = N_PROGRAM;
  int line = 1;
  std::string s;            // operator, name, property, hint
  std::int64_t iv = 0;      // integer literal
  double fv = 0;            // float literal
  std::string strval;       // string/regex literal
  std::string strval2;      // regex flags
  bool is_int = true;
  bool is_str = false;  // true for string literals
  std::vector<Node*> a;     // children (meaning per kind)
  std::vector<Node*> body;  // statement list for blocks/switch
  std::vector<std::unique_ptr<Node>> pool;  // ownership (not used here; arena-style)
};

// Minimal parser: produces a Node tree from a token stream.
struct Parser {
  std::vector<Token>& T;
  std::size_t i = 0;
  std::vector<std::unique_ptr<Node>> pool;
  std::vector<std::string> diagnostics;

  Parser(std::vector<Token>& t) : T(t) {}

  Node* mk(NK k, int line) {
    pool.emplace_back(new Node());
    Node* n = pool.back().get();
    n->k = k;
    n->line = line;
    return n;
  }
  const Token& cur() const { return T[i]; }
  bool eof() const { return i >= T.size() || T[i].kind == TK_EOF; }
  void advance() { if (i < T.size()) i++; }
  bool at_op(const char* o) const { return !eof() && T[i].kind == TK_OP && T[i].value == o; }
  bool at_kw(const char* w) const { return !eof() && T[i].kind == TK_KEYWORD && T[i].value == w; }

  Node* parse_program();
  Node* parse_statement();
  Node* parse_block();
  Node* parse_var();
  Node* parse_if();
  Node* parse_while();
  Node* parse_do();
  Node* parse_for();
  Node* parse_return();
  Node* parse_function();
  Node* parse_switch();
  Node* parse_class();
  Node* parse_try();
  Node* parse_invalidate();
  Node* parse_property();
  Node* parse_throw();
  Node* parse_expression();
  Node* parse_assignment();
  Node* parse_ternary();
  Node* parse_binary(int min_prec);
  Node* parse_unary();
  Node* parse_postfix();
  Node* parse_primary();
  Node* parse_expression_statement();
  Node* parse_paren_expr();
  Node* parse_arg_list();
  Node* parse_array_literal();
  Node* parse_object_literal();
  Node* parse_dictionary_literal(int line);
  Node* parse_new();

  static bool is_unary_keyword(const std::string& w) {
    return w == "typeof" || w == "void" || w == "delete";
  }
  static bool is_binary_keyword(const std::string& w) {
    return w == "in" || w == "instanceof" || w == "incontextof";
  }
  static int prec(const std::string& op) {
    if (op == "||" || op == "??") return 2;
    if (op == "&&") return 3;
    if (op == "|") return 4;
    if (op == "^") return 5;
    if (op == "&") return 6;
    if (op == "==" || op == "!=" || op == "===" || op == "!==" || op == "in" || op == "instanceof" || op == "incontextof") return 7;
    if (op == "<" || op == ">" || op == "<=" || op == ">=") return 8;
    if (op == "<<" || op == ">>") return 9;
    if (op == "+" || op == "-") return 10;
    if (op == "*" || op == "/" || op == "%") return 11;
    if (op == "**") return 12;
    return -1;
  }
  static bool is_assign_op(const std::string& o) {
    return o == "=" || o == "+=" || o == "-=" || o == "*=" || o == "/=" || o == "%=" || o == "&=" || o == "|=" || o == "^=";
  }
};

Node* parse(std::string_view src);
void print_ast(Node* n, int indent = 0);

} // namespace tjs
} // namespace nfcast
