// A SPIR-V module as tools/gc7000 needs it: the types, constants, variables, names and decorations, and the one
// entry point's code after spirv-opt has inlined everything into it (docs/notes/gc7000.md).
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gc7000::spv {

enum Op : uint16_t {
  OpUndef = 1, OpSource = 3, OpName = 5, OpMemberName = 6, OpExtInstImport = 11, OpExtInst = 12,
  OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19,
  OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeMatrix = 24, OpTypeImage = 25,
  OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeStruct = 30, OpTypePointer = 32,
  OpTypeFunction = 33, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43, OpConstantComposite = 44,
  OpConstantNull = 46, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpStore = 62,
  OpAccessChain = 65, OpDecorate = 71, OpMemberDecorate = 72, OpVectorExtractDynamic = 77, OpVectorInsertDynamic = 78, OpVectorShuffle = 79, OpCompositeConstruct = 80,
  OpCompositeExtract = 81, OpCompositeInsert = 82, OpCopyObject = 83, OpTranspose = 84, OpSampledImage = 86,
  OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88, OpImageSampleProjImplicitLod = 91,
  OpImageSampleProjExplicitLod = 92, OpImageFetch = 95, OpImage = 100, OpImageQuerySizeLod = 103,
  OpConvertFToU = 109, OpConvertFToS = 110, OpConvertSToF = 111, OpConvertUToF = 112, OpBitcast = 124,
  OpSNegate = 126, OpFNegate = 127, OpIAdd = 128, OpFAdd = 129, OpISub = 130, OpFSub = 131, OpIMul = 132,
  OpFMul = 133, OpUDiv = 134, OpSDiv = 135, OpFDiv = 136, OpUMod = 137, OpSRem = 138, OpSMod = 139, OpFRem = 140,
  OpFMod = 141, OpVectorTimesScalar = 142, OpMatrixTimesScalar = 143, OpVectorTimesMatrix = 144,
  OpMatrixTimesVector = 145, OpMatrixTimesMatrix = 146, OpDot = 148, OpAny = 154, OpAll = 155, OpIsNan = 156,
  OpIsInf = 157, OpLogicalEqual = 164, OpLogicalNotEqual = 165, OpLogicalOr = 166, OpLogicalAnd = 167,
  OpLogicalNot = 168, OpSelect = 169, OpIEqual = 170, OpINotEqual = 171, OpUGreaterThan = 172,
  OpSGreaterThan = 173, OpUGreaterThanEqual = 174, OpSGreaterThanEqual = 175, OpULessThan = 176,
  OpSLessThan = 177, OpULessThanEqual = 178, OpSLessThanEqual = 179, OpFOrdEqual = 180, OpFUnordEqual = 181,
  OpFOrdNotEqual = 182, OpFUnordNotEqual = 183, OpFOrdLessThan = 184, OpFUnordLessThan = 185,
  OpFOrdGreaterThan = 186, OpFUnordGreaterThan = 187, OpFOrdLessThanEqual = 188, OpFUnordLessThanEqual = 189,
  OpFOrdGreaterThanEqual = 190, OpFUnordGreaterThanEqual = 191, OpShiftRightLogical = 194,
  OpShiftRightArithmetic = 195, OpShiftLeftLogical = 196, OpBitwiseOr = 197, OpBitwiseXor = 198,
  OpBitwiseAnd = 199, OpNot = 200, OpDPdx = 207, OpDPdy = 208, OpFwidth = 209, OpPhi = 245, OpLoopMerge = 246,
  OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252,
  OpReturn = 253, OpUnreachable = 255,
};

// GLSL.std.450 instruction numbers used here
enum Glsl : uint32_t {
  GRound = 1, GRoundEven = 2, GTrunc = 3, GFAbs = 4, GSAbs = 5, GFSign = 6, GSSign = 7, GFloor = 8, GCeil = 9,
  GFract = 10, GSin = 13, GCos = 14, GTan = 15, GAsin = 16, GAcos = 17, GAtan = 18, GAtan2 = 25, GPow = 26,
  GExp = 27, GLog = 28, GExp2 = 29, GLog2 = 30, GSqrt = 31, GInverseSqrt = 32, GFMin = 37, GUMin = 38,
  GSMin = 39, GFMax = 40, GUMax = 41, GSMax = 42, GFClamp = 43, GUClamp = 44, GSClamp = 45, GFMix = 46,
  GStep = 48, GSmoothStep = 49, GFma = 50, GLength = 66, GDistance = 67, GCross = 68, GNormalize = 69,
  GReflect = 71,
};

enum Storage : uint32_t { SUniformConstant = 0, SInput = 1, SUniform = 2, SOutput = 3, SPrivate = 6, SFunction = 7,
                          SPushConstant = 9 };
enum Builtin : int { BPosition = 0, BPointSize = 1, BVertexId = 5, BInstanceId = 6, BFragCoord = 15,
                     BPointCoord = 16, BFrontFacing = 17, BFragDepth = 22, BVertexIndex = 42, BInstanceIndex = 43 };

enum TK { T_OTHER, T_VOID, T_BOOL, T_INT, T_FLOAT, T_VEC, T_MAT, T_ARR, T_STRUCT, T_PTR, T_IMAGE, T_SAMPLED };

struct Type {
  TK k = T_OTHER;
  bool sign = false;           // T_INT
  uint32_t elem = 0, count = 0;  // T_VEC/T_MAT/T_ARR: element type and count; T_PTR: pointee; T_SAMPLED: image
  uint32_t storage = 0;        // T_PTR
  uint32_t dim = 0;            // T_IMAGE: 0 1D, 1 2D, 2 3D, 3 Cube; elem: the sampled type
  bool depth = false, arrayed = false;  // T_IMAGE
  std::vector<uint32_t> members;
};

struct Inst {
  uint16_t op = 0;
  uint32_t type = 0, id = 0;   // result type and result id, 0 when the instruction has none
  std::vector<uint32_t> a;     // the operands after the result id
};

struct Block {
  uint32_t label = 0;
  std::vector<Inst> body;      // the terminator last
};

struct Var {
  uint32_t id = 0, type = 0, storage = 0;  // type: the pointee
  std::string name;
  int location = -1, binding = -1, builtin = -1;
  bool flat = false;
};

struct Module {
  uint32_t model = 0;                       // 0 vertex, 4 fragment
  std::map<uint32_t, Type> types;
  std::map<uint32_t, std::vector<uint32_t>> consts;  // flattened words (bool: 0 or 1)
  std::map<uint32_t, uint32_t> const_type;
  std::map<uint32_t, std::string> names;
  std::map<uint64_t, std::string> member_names;  // (struct << 32 | member)
  std::map<uint64_t, int> member_builtin;
  std::map<uint32_t, Var> vars;             // module-scope and function-scope
  std::vector<uint32_t> var_order;
  uint32_t glsl_ext = 0;
  std::vector<Block> blocks;                // the entry point's, in order

  uint32_t scalars(uint32_t type) const;    // the type's size in 32-bit words, flattened
  TK scalar_kind(uint32_t type) const;      // T_FLOAT, T_INT (signed or not: see is_signed), T_BOOL
  bool is_signed(uint32_t type) const;
  uint32_t components(uint32_t type) const; // a vector's, 1 for a scalar
  const Type &type(uint32_t id) const;
};

bool read(const std::vector<uint32_t> &words, Module &m, std::string &err);

}  // namespace gc7000::spv
