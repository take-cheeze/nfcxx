// nfcast-py hot-code lowering (docs/notes/nfcast-py-faster-cpython.md, Stage 3/4): lower a hot code
// object whose instructions are all in the suspension-free subset to generated C++, the precompiled
// replacement for a runtime JIT (no executable memory on wasm/PSP). The generated functions operate on
// the frame's own stack through the Lowered codegen API and never suspend: no calls, yields, exception
// regions, globals or attributes. Eligibility is structural; hotness (tier 1, stable specialization)
// is decided by the caller, which invokes the generated dispatcher only for code it has promoted.
//
// Usage: nfcast-py-lower INPUT.py [-o OUTPUT.cpp]   (default: OUTPUT.cpp next to INPUT.py)
// Emits one lowered function per eligible code object plus:
//   St nfcast_py_lowered(StateImpl* I, Frame* f)      -- dispatch on f->code->qualname
//   const char* const* nfcast_py_lowered_names()      -- the eligible qualnames
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "nfcast_py_impl.hpp"

using namespace nfcast::py;

namespace {

std::string sanitize(const std::string& q) {
  std::string out;
  for (char c : q) out += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
  return out;
}

bool const_ok(Value v) {
  return v.t == T_NULL || v.t == T_NONE || v.t == T_BOOL || v.t == T_INT || v.t == T_FLOAT ||
         (v.t == T_OBJ && v.o->kind == K_STR);
}

// The range pattern: LOAD_GLOBAL "range"; n LOAD_FAST/LOAD_CONST (int consts); CALL n; GET_ITER.
// Returns the number of range arguments when the pattern starts at pc, else 0.
int range_pattern(const Code* c, std::size_t pc) {
  if (pc >= c->code.size() || c->code[pc].op != LOAD_GLOBAL) return 0;
  Str* nm = c->names[static_cast<std::size_t>(c->code[pc].arg)];
  if (!nm || nm->s != "range") return 0;
  for (int n = 1; n <= 3; n++) {
    std::size_t k = pc + 1;
    bool ok = true;
    for (int a = 0; a < n && ok; a++, k++) {
      if (k >= c->code.size()) ok = false;
      else if (c->code[k].op == LOAD_FAST) ok = true;
      else if (c->code[k].op == LOAD_CONST && c->consts[static_cast<std::size_t>(c->code[k].arg)].t == T_INT) ok = true;
      else ok = false;
    }
    if (ok && k + 1 < c->code.size() && c->code[k].op == CALL && c->code[k].arg == n && c->code[k + 1].op == GET_ITER)
      return n;
  }
  return 0;
}

bool eligible(const Code* c) {
  if (c->excs.size() || (c->flags & (CO_VARARGS | CO_VARKW | CO_GENERATOR | CO_NAMES))) return false;
  if (!c->cellvars.empty() || !c->freevars.empty()) return false;
  // A jump into the middle of a range pattern would break the collapse: reject those.
  std::set<std::size_t> targets;
  for (const Instr& in : c->code)
    if (in.op == JUMP || in.op == POP_JUMP_IF_FALSE || in.op == POP_JUMP_IF_TRUE || in.op == FOR_ITER)
      targets.insert(static_cast<std::size_t>(in.arg));
  for (std::size_t pc = 0; pc < c->code.size(); pc++)
    if (int n = range_pattern(c, pc))
      for (std::size_t k = pc + 1; k <= pc + static_cast<std::size_t>(n) + 2; k++)
        if (targets.count(k)) return false;
  for (std::size_t pc = 0; pc < c->code.size();) {
    if (int n = range_pattern(c, pc)) {
      pc += static_cast<std::size_t>(n) + 3;
      continue;
    }
    const Instr& in = c->code[pc++];
    switch (in.op) {
      case NOP:
      case POP_TOP:
      case LOAD_FAST:
      case STORE_FAST:
      case BINARY_OP:
      case INPLACE_OP:
      case UNARY_NEG:
      case UNARY_POS:
      case UNARY_NOT:
      case UNARY_INVERT:
      case COMPARE_OP:
      case JUMP:
      case POP_JUMP_IF_FALSE:
      case POP_JUMP_IF_TRUE:
      case GET_ITER:
      case FOR_ITER:
      case BUILD_LIST:
      case BUILD_TUPLE:
      case RETURN_VALUE:
        break;
      case LOAD_CONST:
        if (!const_ok(c->consts[static_cast<std::size_t>(in.arg)])) return false;
        break;
      default:
        return false;
    }
  }
  return true;
}

void emit_function(std::ostream& out, const Code* c) {
  std::set<std::size_t> targets;
  for (const Instr& in : c->code)
    if (in.op == JUMP || in.op == POP_JUMP_IF_FALSE || in.op == POP_JUMP_IF_TRUE || in.op == FOR_ITER)
      targets.insert(static_cast<std::size_t>(in.arg));
  auto label = [&](std::size_t pc) {
    if (targets.count(pc)) out << "  L" << pc << ":\n";
  };
  out << "static St lower_" << sanitize(c->qualname->s) << "(StateImpl* I, Frame* f) {\n";
  for (std::size_t pc = 0; pc < c->code.size();) {
    if (int n = range_pattern(c, pc)) {
      label(pc);
      for (int a = 0; a < n; a++) {  // push the range arguments first, then collapse CALL+GET_ITER
        const Instr& ai = c->code[pc + 1 + static_cast<std::size_t>(a)];
        out << (ai.op == LOAD_FAST ? "    Lowered::push(f, f->r[" : "    Lowered::push(f, f->code->consts[")
            << ai.arg << "]);\n";
      }
      out << "    if (!Lowered::range_iter(I, f, " << n << ")) return ST_ERR;\n";
      pc += static_cast<std::size_t>(n) + 3;  // LOAD_GLOBAL, n args, CALL, GET_ITER
      continue;
    }
    const Instr& in = c->code[pc];
    label(pc);
    pc++;
    switch (in.op) {
      case NOP: break;
      case POP_TOP: out << "    Lowered::pop(f);\n"; break;
      case LOAD_CONST: out << "    Lowered::push(f, f->code->consts[" << in.arg << "]);\n"; break;
      case LOAD_FAST: out << "    Lowered::push(f, f->r[" << in.arg << "]);\n"; break;
      case STORE_FAST: out << "    f->r[" << in.arg << "] = Lowered::pop(f);\n"; break;
      case BINARY_OP:
      case INPLACE_OP:
        out << "    { Value b_ = Lowered::pop(f); Value a_ = Lowered::pop(f); if (!Lowered::binop(I, f, " << in.arg
            << ", a_, b_, " << (in.op == INPLACE_OP ? "true" : "false") << ")) return ST_ERR; }\n";
        break;
      case UNARY_NEG:
      case UNARY_POS:
      case UNARY_NOT:
      case UNARY_INVERT:
        out << "    { Value a_ = Lowered::pop(f); if (!Lowered::unary(I, f, " << in.op << ", a_)) return ST_ERR; }\n";
        break;
      case COMPARE_OP:
        out << "    { Value b_ = Lowered::pop(f); Value a_ = Lowered::pop(f); if (!Lowered::compare(I, f, "
            << in.arg << ", a_, b_)) return ST_ERR; }\n";
        break;
      case JUMP: out << "    goto L" << in.arg << ";\n"; break;
      case POP_JUMP_IF_FALSE:
        out << "    { Value v_ = Lowered::pop(f); bool t_; if (!Lowered::truthy(I, v_, t_)) return ST_ERR; if (!t_) goto L"
            << in.arg << "; }\n";
        break;
      case POP_JUMP_IF_TRUE:
        out << "    { Value v_ = Lowered::pop(f); bool t_; if (!Lowered::truthy(I, v_, t_)) return ST_ERR; if (t_) goto L"
            << in.arg << "; }\n";
        break;
      case GET_ITER:
        out << "    { Value v_ = Lowered::pop(f); if (!Lowered::get_iter(I, f, v_)) return ST_ERR; }\n";
        break;
      case FOR_ITER:
        out << "    { Value out_; if (!Lowered::for_iter(I, f, out_)) goto L" << in.arg
            << "; Lowered::push(f, out_); }\n";
        break;
      case BUILD_LIST:
        out << "    if (!Lowered::build_list(I, f, " << in.arg << ")) return ST_ERR;\n";
        break;
      case BUILD_TUPLE:
        out << "    if (!Lowered::build_tuple(I, f, " << in.arg << ")) return ST_ERR;\n";
        break;
      case RETURN_VALUE:
        out << "    return Lowered::finish(I, f, Lowered::pop(f));\n";
        break;
      default: break;  // unreachable: eligible() filtered the set
    }
  }
  out << "  return ST_ERR;  // fell off the end: unreachable for eligible code\n}\n\n";
}

void walk(StateImpl* I, Code* c, std::set<Code*>& seen, std::vector<Code*>& hot) {
  if (!c || !seen.insert(c).second) return;
  for (Value v : c->consts)
    if (v.t == T_OBJ && v.o->kind == K_CODE) walk(I, static_cast<Code*>(v.o), seen, hot);
  if (c->qualname && eligible(c)) hot.push_back(c);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s INPUT.py [-o OUTPUT.cpp]\n", argv[0]);
    return 2;
  }
  std::string input = argv[1], output;
  for (int i = 2; i < argc; i++) {
    if (std::string(argv[i]) == "-o" && i + 1 < argc) {
      output = argv[++i];
    } else {
      fprintf(stderr, "nfcast-py-lower: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  if (output.empty()) {
    output = input;
    auto dot = output.rfind('.');
    output = dot == std::string::npos ? output + ".cpp" : output.substr(0, dot) + ".cpp";
  }
  std::ifstream in(input, std::ios::binary);
  if (!in) {
    fprintf(stderr, "nfcast-py-lower: cannot read %s\n", input.c_str());
    return 1;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  State S;
  std::string err;
  int line = 0;
  Code* module = S.I->compile(ss.str(), input, M_EXEC, err, line);
  if (!module) {
    fprintf(stderr, "nfcast-py-lower: %s: %s\n", input.c_str(), err.c_str());
    return 1;
  }
  std::vector<Code*> hot;
  std::set<Code*> seen;
  walk(S.I, module, seen, hot);
  std::ofstream out(output, std::ios::binary | std::ios::trunc);
  if (!out) {
    fprintf(stderr, "nfcast-py-lower: cannot write %s\n", output.c_str());
    return 1;
  }
  out << "// Generated by tools/nfcast-py-lower from " << input << " -- do not edit.\n"
         "#include \"nfcast_py_impl.hpp\"\n\nnamespace nfcast::py {\n\n";
  for (Code* c : hot) emit_function(out, c);
  out << "St nfcast_py_lowered(StateImpl* I, Frame* f) {\n";
  for (Code* c : hot)
    out << "  if (f->code->qualname->s == \"" << c->qualname->s << "\") return lower_" << sanitize(c->qualname->s)
        << "(I, f);\n";
  out << "  return ST_ERR;\n}\n\n"
         "const char* const* nfcast_py_lowered_names() {\n  static const char* const names[] = {";
  for (Code* c : hot) out << " \"" << c->qualname->s << "\",";
  out << " nullptr };\n  return names;\n}\n\n}  // namespace nfcast::py\n";
  if (!out) {
    fprintf(stderr, "nfcast-py-lower: writing %s failed\n", output.c_str());
    return 1;
  }
  fprintf(stderr, "nfcast-py-lower: lowered %zu code object(s) from %s -> %s\n", hot.size(), input.c_str(),
          output.c_str());
  return 0;
}
