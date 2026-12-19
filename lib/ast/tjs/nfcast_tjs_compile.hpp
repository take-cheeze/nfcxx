// nfcast-tjs compiler (M3): AST -> simple IR.
#pragma once
#include "nfcast_tjs_parse.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nfcast {
namespace tjs {

enum Op {
  OP_NOP = 0,
  OP_PUSH_CONST,
  OP_PUSH_VAR,
  OP_POP_VAR,
  OP_BINOP,
  OP_UNARY,
  OP_POSTFIX,
  OP_CALL,
  OP_RETURN,
  OP_JUMP,
  OP_JUMP_IF_FALSE,
  OP_LABEL,
  OP_NEW,
};

struct Instr {
  Op op = OP_NOP;
  std::string s;
  std::int64_t iv = 0;
  double fv = 0;
  bool is_int = true;
  int line = 0;
};

struct Code {
  std::vector<Instr> ins;
};

Code compile(Node* root);
void print_code(const Code& c);

} // namespace tjs
} // namespace nfcast
