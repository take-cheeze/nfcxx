// The SPIR-V reader of tools/gc7000 (spirv.hpp).
#include "spirv.hpp"

#include <iterator>

namespace gc7000::spv {

static const Type NONE;
const Type &Module::type(uint32_t id) const {
  auto t = types.find(id);
  return t == types.end() ? NONE : t->second;
}

uint32_t Module::scalars(uint32_t id) const {
  const Type &t = type(id);
  switch (t.k) {
  case T_BOOL: case T_INT: case T_FLOAT: return 1;
  case T_VEC: case T_MAT: case T_ARR: return t.count * scalars(t.elem);
  case T_STRUCT: {
    uint32_t n = 0;
    for (uint32_t m : t.members) n += scalars(m);
    return n;
  }
  default: return 0;
  }
}

TK Module::scalar_kind(uint32_t id) const {
  const Type &t = type(id);
  if (t.k == T_VEC || t.k == T_MAT || t.k == T_ARR) return scalar_kind(t.elem);
  return t.k;
}

bool Module::is_signed(uint32_t id) const {
  const Type &t = type(id);
  if (t.k == T_VEC || t.k == T_MAT || t.k == T_ARR) return is_signed(t.elem);
  return t.k == T_INT && t.sign;
}

uint32_t Module::components(uint32_t id) const {
  const Type &t = type(id);
  return t.k == T_VEC ? t.count : 1;
}

static std::string str(const std::vector<uint32_t> &w, size_t from, size_t *end = nullptr) {
  std::string s;
  size_t i = from;
  for (; i < w.size(); i++) {
    uint32_t x = w[i];
    bool done = false;
    for (int b = 0; b < 4; b++) {
      char c = (char)(x >> (8 * b));
      if (!c) {
        done = true;
        break;
      }
      s += c;
    }
    if (done) break;
  }
  if (end) *end = i + 1;
  return s;
}

// which instructions have a result type and a result id
static void shape(uint16_t op, bool &has_type, bool &has_id) {
  has_type = has_id = false;
  switch (op) {
  case OpExtInstImport: case OpTypeVoid: case OpTypeBool: case OpTypeInt: case OpTypeFloat: case OpTypeVector:
  case OpTypeMatrix: case OpTypeImage: case OpTypeSampler: case OpTypeSampledImage: case OpTypeArray:
  case OpTypeStruct: case OpTypePointer: case OpTypeFunction: case OpLabel:
    has_id = true;
    return;
  case OpName: case OpMemberName: case OpSource: case OpMemoryModel: case OpEntryPoint: case OpExecutionMode:
  case OpCapability: case OpFunctionEnd: case OpStore: case OpDecorate: case OpMemberDecorate: case OpLoopMerge:
  case OpSelectionMerge: case OpBranch: case OpBranchConditional: case OpSwitch: case OpKill: case OpReturn:
  case OpUnreachable:
    return;
  case 2: case 4: case 8: case 10: case 317: case 330:  // OpSourceContinued, OpSourceExtension, OpLine,
    return;                                              // OpExtension, OpNoLine, OpModuleProcessed
  case 7:                                                // OpString
    has_id = true;
    return;
  default:
    // everything else this reader meets has a type and a result (values, OpFunction, OpVariable, constants)
    has_type = has_id = true;
    return;
  }
}

bool read(const std::vector<uint32_t> &w, Module &m, std::string &err) {
  if (w.size() < 5 || w[0] != 0x07230203) return err = "not a SPIR-V module", false;
  bool in_fn = false, seen_fn = false;
  for (size_t i = 5; i < w.size();) {
    uint16_t op = (uint16_t)w[i], n = (uint16_t)(w[i] >> 16);
    if (!n || i + n > w.size()) return err = "truncated instruction", false;
    std::vector<uint32_t> ops(w.begin() + i + 1, w.begin() + i + n);
    i += n;
    bool has_type, has_id;
    shape(op, has_type, has_id);
    Inst in;
    in.op = op;
    size_t k = 0;
    if (has_type) in.type = ops[k++];
    if (has_id) in.id = ops[k++];
    in.a.assign(ops.begin() + k, ops.end());
    switch (op) {
    case OpName: m.names[ops[0]] = str(ops, 1); break;
    case OpMemberName: m.member_names[(uint64_t)ops[0] << 32 | ops[1]] = str(ops, 2); break;
    case OpExtInstImport:
      if (str(ops, 1) == "GLSL.std.450") m.glsl_ext = ops[0];
      break;
    case OpEntryPoint: m.model = ops[0]; break;
    case OpDecorate:
      if (ops[1] == 30) m.vars[ops[0]].location = (int)ops[2];       // Location; vars filled in later
      else if (ops[1] == 33) m.vars[ops[0]].binding = (int)ops[2];   // Binding
      else if (ops[1] == 11) m.vars[ops[0]].builtin = (int)ops[2];   // BuiltIn
      else if (ops[1] == 14) m.vars[ops[0]].flat = true;              // Flat
      break;
    case OpMemberDecorate:
      if (ops[2] == 11) m.member_builtin[(uint64_t)ops[0] << 32 | ops[1]] = (int)ops[3];
      break;
    case OpTypeVoid: m.types[in.id].k = T_VOID; break;
    case OpTypeBool: m.types[in.id].k = T_BOOL; break;
    case OpTypeInt: {
      Type &t = m.types[in.id];
      t.k = T_INT, t.sign = in.a[1] != 0;
      if (in.a[0] != 32) return err = "an integer type that is not 32 bits", false;
      break;
    }
    case OpTypeFloat:
      m.types[in.id].k = T_FLOAT;
      if (in.a[0] != 32) return err = "a float type that is not 32 bits", false;
      break;
    case OpTypeVector: case OpTypeMatrix: {
      Type &t = m.types[in.id];
      t.k = op == OpTypeVector ? T_VEC : T_MAT, t.elem = in.a[0], t.count = in.a[1];
      break;
    }
    case OpTypeArray: {
      Type &t = m.types[in.id];
      t.k = T_ARR, t.elem = in.a[0];
      auto c = m.consts.find(in.a[1]);
      if (c == m.consts.end()) return err = "an array whose length is not a constant", false;
      t.count = c->second[0];
      break;
    }
    case OpTypeStruct: m.types[in.id].k = T_STRUCT, m.types[in.id].members = in.a; break;
    case OpTypePointer: m.types[in.id].k = T_PTR, m.types[in.id].storage = in.a[0], m.types[in.id].elem = in.a[1]; break;
    case OpTypeImage: {
      Type &t = m.types[in.id];
      t.k = T_IMAGE, t.elem = in.a[0], t.dim = in.a[1], t.depth = in.a[2] == 1, t.arrayed = in.a[3] != 0;
      break;
    }
    case OpTypeSampledImage: m.types[in.id].k = T_SAMPLED, m.types[in.id].elem = in.a[0]; break;
    case OpConstant: m.consts[in.id] = in.a, m.const_type[in.id] = in.type; break;
    case OpConstantTrue: case OpConstantFalse:
      m.consts[in.id] = {op == OpConstantTrue ? 1u : 0u}, m.const_type[in.id] = in.type;
      break;
    case OpUndef:  // any value will do: zeros, as the interpreter gives one inside a function
      if (in_fn) {
        if (!m.blocks.empty()) m.blocks.back().body.push_back(in);
        break;
      }
      [[fallthrough]];
    case OpConstantNull:
      m.consts[in.id] = std::vector<uint32_t>(m.scalars(in.type), 0), m.const_type[in.id] = in.type;
      break;
    case OpConstantComposite: {
      std::vector<uint32_t> v;
      for (uint32_t c : in.a) {
        auto e = m.consts.find(c);
        if (e == m.consts.end()) return err = "a composite constant of something not a constant", false;
        v.insert(v.end(), e->second.begin(), e->second.end());
      }
      m.consts[in.id] = v, m.const_type[in.id] = in.type;
      break;
    }
    case OpFunction:
      if (seen_fn) return err = "more than one function: was spirv-opt run?", false;
      in_fn = seen_fn = true;
      break;
    case OpFunctionEnd: in_fn = false; break;
    case OpLabel:
      if (in_fn) m.blocks.push_back(Block{in.id, {}});
      break;
    case OpVariable: {
      Var &v = m.vars[in.id];
      v.id = in.id, v.type = m.type(in.type).elem, v.storage = in.a[0];
      m.var_order.push_back(in.id);
      if (in_fn && !m.blocks.empty()) m.blocks.back().body.push_back(in);
      break;
    }
    default:
      if (in_fn && !m.blocks.empty()) m.blocks.back().body.push_back(in);
      else if (in_fn) return err = "an instruction before the first label", false;
      break;
    }
  }
  for (auto it = m.vars.begin(); it != m.vars.end();)  // decorations of ids that are not variables
    it = it->second.id ? std::next(it) : m.vars.erase(it);
  for (auto &[id, v] : m.vars) {
    auto n = m.names.find(id);
    if (n != m.names.end()) v.name = n->second;
  }
  if (m.blocks.empty()) return err = "no function body", false;
  return true;
}

}  // namespace gc7000::spv
