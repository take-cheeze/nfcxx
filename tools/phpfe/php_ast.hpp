// The PHP front end's syntax tree (docs/notes/php-pathb.md): what php_parse.cpp reads from a PHP 8.3 source file and
// php_lower.cpp lowers to the Path B IR. The subset is listed in the note; anything outside it is refused by name, at
// parse time (a construct the parser does not take) or at lowering time.
#ifndef NFCXX_PHP_AST_HPP
#define NFCXX_PHP_AST_HPP

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace php {

// A construct outside the subset: `refused: WHAT (line N)`, exit status 3.
struct Refused : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// A source PHP itself would not compile: `syntax error: ...`, exit status 1.
struct SyntaxError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void refuse(const std::string &what, int line);

struct Expr;
struct Stmt;
using ExprP = std::unique_ptr<Expr>;
using StmtP = std::unique_ptr<Stmt>;

enum class EK {
  Int,         // ival
  Float,       // dval
  Str,         // sval (the bytes)
  Const,       // name: true, false, null, PHP_EOL, PHP_INT_MAX, ... (lowercased for true/false/null)
  Var,         // name (without $)
  Array,       // items: kids[i] the value, keys[i] the key or null; also the target of [$a, $b] = ...
  Index,       // kids[0] the base, kids[1] the offset or null ($a[] as a write target)
  Assign,      // kids[0] the target, kids[1] the value
  AssignOp,    // op; kids[0] target, kids[1] value (op is a binary operator, or kCoalesceOp for the null-coalescing assignment)
  Bin,         // op; kids[0], kids[1]
  And, Or, Xor,  // short-circuit && and ||, `and` and `or`; xor evaluates both
  Unary,       // op (PHPOP_NEG, PLUS, BNOT, NOT, CAST_*); kids[0]
  IncDec,      // op (PHPOP_PRE_INC, ...); kids[0] the target
  Ternary,     // kids[0] ? kids[1] : kids[2]; kids[1] null for ?:
  Coalesce,    // kids[0] ?? kids[1]
  Call,        // name (lowercased); kids the arguments
  Isset,       // kids
  Empty,       // kids[0]
  Print,       // kids[0]
  Exit,        // kids[0] or none
};

struct Expr {
  EK k;
  int line = 0;
  int op = 0;
  long long ival = 0;
  double dval = 0;
  std::string sval;  // Str bytes, Var / Const / Call name
  std::vector<ExprP> kids;
  std::vector<ExprP> keys;  // Array keys (null when implicit)
  Expr(EK kind, int ln) : k(kind), line(ln) {}
};

// A parameter of a function: its name, default (or null), and declared type (empty: none; "?int" nullable).
struct Param {
  std::string name;
  ExprP def;
  std::string type;
  int line = 0;
};

enum class SK { Echo, ExprS, If, While, DoWhile, For, Foreach, Switch, Break, Continue, Return, Block, Unset, Nop };

struct SwitchCase {
  ExprP match;  // null: default
  std::vector<StmtP> body;
};

struct Stmt {
  SK k;
  int line = 0;
  std::vector<ExprP> exprs;  // Echo: the values; ExprS: [0]; If/While/DoWhile: [0] the condition; Return: [0] or none;
                             // Foreach: [0] subject, [1] value target, [2] key target or absent; Switch: [0] subject;
                             // Unset: the targets
  std::vector<ExprP> init, cond, step;  // For
  std::vector<StmtP> body;              // the body; If: the then branch
  std::vector<StmtP> els;               // If: the else branch (an elseif is an If inside it)
  std::vector<SwitchCase> cases;
  int depth = 1;                        // Break / Continue: the number of loops
  Stmt(SK kind, int ln) : k(kind), line(ln) {}
};

struct Function {
  std::string name;   // as written
  std::string lname;  // lowercased (PHP function names are case-insensitive)
  std::vector<Param> params;
  std::string ret_type;
  std::vector<StmtP> body;
  int line = 0;
};

struct Program {
  std::vector<Function> functions;
  std::vector<StmtP> main;  // the top-level code
  bool strict_types = false;
};

Program parse(const std::string &src);

}  // namespace php

#endif  // NFCXX_PHP_AST_HPP
