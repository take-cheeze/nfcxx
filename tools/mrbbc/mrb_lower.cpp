// mruby 4.0 RITE -> Path B IR (docs/notes/mrbbc-pathb.md, section "The lowering").
//
// The main program becomes one IR function `mrb_irep_0(MV *ret)`. A function keeps its registers in one frame, a
// contiguous array of MV (a tagged word of 8 or 4 bytes, or a 16-byte tag and int64: LowerOptions::value_bytes, see the
// value layout helpers below and tests/mrbbc/runtime/mrbrt.h); R(i) is the address %r<i>, the frame plus kV() i. The value
// the program returns is written to *ret.
//
// A method (a child irep that a TDEF defines) is `mrb_m<N>(MV *ret, MV *argv, MV *blk, long argc, long kw)`: argv[0] is self
// and argv[1..argc] the positional arguments the call gave; kw is 1 when the call gave keyword arguments, whose hash is
// argv[argc+1]. The prologue binds them to R(1)..R(len) (and the keyword hash to R(len+1)) by mrbbc_bind, as vm.c's ENTER
// does; the optional parameters that were not given are set by their defaults, entered at the jump OP_ENTER picks. blk is
// the block the call gave (nil if none). A
// self call (SSEND, SSEND0, SSENDB) copies R(0) and the arguments into a vector of its own, asks the runtime for the
// method's number (mrbbc_find: the latest definition of the name, and the count is checked there), and calls the
// function of that number. The method table is filled when the TDEF runs (mrbbc_def), as mruby defines the method then.
//
// A block (a child irep that a BLOCK names) is `mrb_b<N>(MV *ret, MV *argv, long argc, MV *frame, MV *home, MV *disp)`: argv[0]
// is the self the block was made in, argv[1..argc] the arguments the yield gave, frame is the frame of the function that
// made the block (its registers are the block's outer locals, GETUPVAR and SETUPVAR at level 0), home is the frame of the
// method a `return` in the block leaves, and disp the frames of the creators past frame (level L >= 1 is disp[L-1]; for a
// block nested three or more deep, see mrbbc_block_nested). BLOCK makes a closure in a slot of the caller (block number, a copy of self, the
// frame, the home), and the value is the closure's address with the BLK tag. A yield (BLKPUSH to get the method's block,
// BLKCALL to call it) dispatches on the block number, as a self call does on the method number. A closure is a heap object,
// and the frame of a function that makes one is on the heap, owned by its closures (makes_frame_closure), so a block may
// outlive the call it was made for: a method's block parameter (`def m(&b)`) is an ordinary value the body may keep, return
// or call later (block_param_unread). A block's RETURN_BLK sets the pending return of its home, and each call on the way passes it up
// (emit_unwind_check) until the home's function takes it.
//
// Integer operators have an inline fast path when both operands hold (small) integers: a signed compare, and an add,
// subtract or multiply whose result is stored when the layout holds it (emit_int_op; in a word layout + and - work on the
// tagged words with an overflow test, emit_word_op). A register a LOADI set just before is an immediate, and a comparison
// that a conditional jump tests next branches without testing the stored value again (KnownInts and Fused, ideas of
// miura1729/mruby's JIT; see above lower_irep). Everything else calls a runtime
// helper (mrbbc_binop for operators, mrbbc_getidx and friends for indexing, mrbbc_send0 for the methods of SEND0),
// which does the rest of mruby's rules. Strings and symbols are data items of the IR module; arrays are built by the
// runtime. The opcodes not handled here are refused by name, as the other producers refuse them.
#include "mrb_lower.hpp"
#include "mrb_gems.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace mrbbc {

namespace {

// Tags and operator numbers of the runtime (tests/mrbbc/runtime/mrbrt.h; the string, array, symbol and block tags are
// 4, 5, 6 and 7).
constexpr int kTagNil = 0, kTagFalse = 1, kTagTrue = 2, kTagInt = 3;
constexpr int kOpAdd = 0, kOpSub = 1, kOpMul = 2, kOpDiv = 3, kOpLt = 4, kOpLe = 5, kOpGt = 6, kOpGe = 7, kOpEq = 8,
              kOpNeq = 9, kOpPow = 10, kOpMod = 11, kOpAnd = 12, kOpOr = 13, kOpXor = 14, kOpCmp = 15, kOpShr = 16;
// The methods of SEND0 (enum mrbbc_method).
constexpr int kMToS = 0, kMSize = 1, kMLength = 2, kMNot = 3, kMInspect = 4, kMFirst = 5, kMJoin = 6, kMName = 7,
    kMSuperclass = 8, kMClass = 9, kMFrozen = 10, kMToI = 11, kMOrd = 12, kMObjectId = 13, kMSource = 14, kMCaptures = 15,
    kMPreMatch = 16, kMPostMatch = 17, kMAbs = 18, kMFreeze = 19, kMDup = 20, kMClone = 21, kMNilP = 22, kMEmptyP = 23,
    kMToSym = 24, kMIntern = 25, kMPop = 26, kMBytesize = 27, kMMax = 28, kMBinary = 29,
    kMRangeBegin = 30, kMRangeEnd = 31, kMRangeExclude = 32, kMLast = 33, kMReverse = 34, kMMessage = 35,
    kMPositiveP = 36, kMNegativeP = 37, kMNonzeroP = 38,
    kMToA = 39, kMValidEncoding = 40, kMInvert = 41, kMEncoding = 42, kMZeroP = 43, kMToF = 44, kMInfiniteP = 45, kMUminus = 46, kMNanP = 47, kMTruncate = 48, kMClear = 49, kMShift = 50, kMKeys = 51, kMValues = 52, kMSort = 53, kMTally = 54, kMUniq = 55, kMEvenP = 56, kMOddP = 57,
    kMChr = 58, kMMin = 59, kMFlatten = 60, kMCompact = 61, kMChars = 62, kMBytes = 63, kMUplus = 64, kMCount = 65, kMCurrent = 66, kMStat = 67,
    kMHash = 68, kMEachIndex = 69, kMBitLength = 70, kMSplit = 71, kMAncestors = 72, kMHashInvert = 73, kMUniqBang = 74,
    kMReal = 75, kMImag = 76, kMConj = 77, kMArg = 78, kMAbs2 = 79, kMRect = 80, kMPolar = 81, kMRealP = 82,
    kMCompareByIdentity = 83, kMSum = 84, kMPath = 85, kMMinmax = 86, kMSvalue = 87, kMToInt = 88, kMAsciiOnly = 89, kMTimesAry = 90,
    kMSucc = 91, kMId2name = 92;
// The one-argument builtins of mrbbc_send1_more and the block methods of mrbbc_blk_misc (enum mrbbc_send1_more, mrbbc_blk_misc).
constexpr int kS1ToI = 0, kS1Count = 1, kS1Take = 2, kS1DeleteAt = 3, kS1Replace = 4, kS1ClockGettime = 5, kS1SliceBang = 6, kS1Cover = 7,
              kS1EachSlice = 8, kS1EachCons = 9, kS1HashDefaultEq = 10, kS1MatchBegin = 11, kS1MatchEnd = 12, kS1MatchOffset = 13,
              kS1AnyP = 14, kS1NoneP = 15, kS1AllP = 16, kS1Div = 17, kS1PopN = 18, kS1Find = 19, kS1HashDefaultProcEq = 20;
constexpr int kBCount = 0, kBNone = 1, kBDeleteIf = 2, kBSort = 3, kBSortBang = 4, kBInject = 5, kBEachCons = 6, kBStep = 7,
              kBEachSlice = 8, kBSub = 9, kBGsub = 10, kBSubBang = 11, kBGsubBang = 12, kBScan = 13, kBZip = 14,
              kBGrep = 15, kBGrepV = 16, kBFill = 17, kBUniq = 18, kBUniqBang = 19, kBReduce = 20, kBPartition = 21,
              kBSortByBang = 22, kBMaxBy = 23, kBMinBy = 24, kBEachPair = 25, kBSum = 26;
// The builtins of any argument count of mrbbc_send_more (enum mrbbc_send_more).
constexpr int kXSliceBang = 0, kXRotate = 1, kXRotateBang = 2, kXUnshift = 3, kXUnshiftSplat = 4, kXTr = 5, kXTrBang = 6,
              kXTrS = 7, kXTrSBang = 8, kXZip = 9, kXTranspose = 10, kXExtname = 11, kXBasename = 12, kXSubBang = 13,
              kXGsubBang = 14, kXGrep = 15, kXGrepV = 16, kXFill = 17, kXCpxPolar = 18, kXCpxRect = 19, kXStep = 20,
              kXInject = 21, kXReduce = 22, kXDig = 23, kXAt = 24, kXExcept = 25, kXSlice = 26, kXValuesAt = 27,
              kXNotMatch = 28, kXHasKey = 29, kXMember = 30, kXFlattenBang = 31, kXCompactBang = 32, kXIntersectP = 33,
              kXOneP = 34, kXAllP = 35, kXToHash = 36, kXLines = 37, kXCeil = 38, kXConcat = 39, kXInsert = 40, kXProduct = 41;
// The mruby core builtins of the Discourse census that no other helper takes (enum mrbbc_core_more): backtrace, exception,
// a blockless reverse_each, clamp, truncate with digits, and select!, keep_if and filter! with a block.
constexpr int kCmBacktrace = 0, kCmException = 1, kCmReverseEach = 2, kCmClamp = 3, kCmTruncate = 4, kCmSelectBang = 5,
              kCmKeepIf = 6, kCmFilterBang = 7;
// The CRuby core builtins of the Discourse census (enum mrbbc_core_extra; append only).
constexpr int kCxCause = 0, kCxSetBacktrace = 1, kCxBacktraceLocations = 2, kCxFullMessage = 3, kCxLineno = 4, kCxLabel = 5,
              kCxBaseLabel = 6, kCxAbsolutePath = 7, kCxCaller = 8, kCxCallerLocations = 9, kCxCvarGet = 10,
              kCxCvarSet = 11, kCxCvarDefined = 12, kCxCvars = 13, kCxConstSet = 14, kCxRemoveIvar = 15,
              kCxInstanceMethods = 16, kCxPublicInstanceMethods = 17, kCxLazy = 18, kCxForce = 19,
              kCxPrivateInstanceMethods = 20, kCxDeconstruct = 21, kCxDeconstructKeys = 22,
              kCxPatValues = 23, kCxExcept = 24, kCxLastMatch = 25,
              kCxRegexpUnion = 26, kCxRegexpEscape = 27;
// Kernel#rand and srand, a generator's rand, Random#seed, Array#shuffle, shuffle! and sample (enum mrbbc_random; append only)
constexpr int kRndKernelRand = 0, kRndRand = 1, kRndSrand = 2, kRndSeed = 3, kRndShuffle = 4, kRndShuffleBang = 5,
              kRndSample = 6, kRndKernelSrand = 7;
// The CRuby core builtin of a name and count (kCx*), or -1 (core_extra_method)
int core_extra_method(const std::string &name, unsigned n) {
  if (n == 0 && name == "cause") return kCxCause;
  if (n == 1 && name == "set_backtrace") return kCxSetBacktrace;
  if (n == 0 && name == "backtrace_locations") return kCxBacktraceLocations;
  if (n == 0 && name == "full_message") return kCxFullMessage;
  if (n == 0 && name == "lineno") return kCxLineno;
  if (n == 0 && name == "label") return kCxLabel;
  if (n == 0 && name == "base_label") return kCxBaseLabel;
  if (n == 0 && name == "absolute_path") return kCxAbsolutePath;
  if (n == 1 && name == "class_variable_get") return kCxCvarGet;
  if (n == 2 && name == "class_variable_set") return kCxCvarSet;
  if (n == 1 && name == "class_variable_defined?") return kCxCvarDefined;
  if (n <= 1 && name == "class_variables") return kCxCvars;
  if (n == 2 && name == "const_set") return kCxConstSet;
  if (n == 1 && name == "remove_instance_variable") return kCxRemoveIvar;
  if (n <= 1 && name == "instance_methods") return kCxInstanceMethods;
  if (n <= 1 && name == "public_instance_methods") return kCxPublicInstanceMethods;
  if (n <= 1 && name == "private_instance_methods") return kCxPrivateInstanceMethods;
  if (n == 0 && name == "lazy") return kCxLazy;
  if (n == 0 && name == "force") return kCxForce;
  // the pattern-matching protocol (an array pattern's deconstruct, a hash pattern's deconstruct_keys) of Array, Hash and
  // Struct/Data instances; a program class defining them is dispatched before
  if (n == 0 && name == "deconstruct") return kCxDeconstruct;
  if (n == 1 && name == "deconstruct_keys") return kCxDeconstructKeys;
  // a hash pattern's internal calls (mruby 4.1's codegen): the values of the keys, false when one is missing, and the Hash
  // without the keys (a **rest)
  if (n == 1 && name == "__pat_values") return kCxPatValues;
  if (n == 1 && name == "__except") return kCxExcept;
  // Regexp.last_match and last_match(n): the last match ($~) and its group n; any other receiver is NoMethodError
  if (n <= 1 && name == "last_match") return kCxLastMatch;
  // Regexp.union(pattern, ...) or union(array) and Regexp.escape/quote(string) (any other receiver is NoMethodError)
  if (n <= 14 && name == "union") return kCxRegexpUnion;
  if (n == 1 && (name == "escape" || name == "quote")) return kCxRegexpEscape;
  return -1;
}
// The blockless calls a fused with_index or each_with_index follows (enum mrbbc_with_index; with_index_kind).
constexpr int kWiMap = 0, kWiEach = 1, kWiSelect = 2, kWiReject = 3, kWiFilterMap = 4, kWiFlatMap = 5;
// The match globals of mrbbc_match_global ($1..$9 and $& are the group numbers; enum mrbbc_match_global).
constexpr int kMgMatch = -1, kMgPre = -2, kMgPost = -3, kMgLastGroup = -4;
// The one-argument String (and Array) builtins (enum mrbbc_str_one): include?, delete_prefix, delete_suffix and their
// bang forms, partition, rpartition, casecmp, casecmp?, equal? and getbyte.
constexpr int kStrInclude = 0, kStrDelPrefix = 1, kStrDelSuffix = 2, kStrPartition = 3, kStrRpartition = 4,
                kStrCasecmp = 5, kStrCasecmpP = 6, kStrEqual = 7, kStrGetbyte = 8, kStrDelPrefixBang = 9,
                kStrDelSuffixBang = 10, kStrAnybits = 11, kStrAllbits = 12, kStrNobits = 13, kStrForceEncoding = 14,
                kStrEncode = 15, kStrEncodeBang = 16;
// The chomp family (enum mrbbc_str_chomp): chomp, chomp!, chop and chop!.
constexpr int kStrChomp = 0, kStrChompBang = 1, kStrChop = 2, kStrChopBang = 3;
// The no-argument mutating String builtins (enum mrbbc_str_mut): strip, lstrip, rstrip and the case mappings, each with
// its bang form.
constexpr int kStrStrip = 0, kStrLstrip = 1, kStrRstrip = 2, kStrStripBang = 3, kStrLstripBang = 4, kStrRstripBang = 5,
                kStrDowncase = 6, kStrUpcase = 7, kStrCapitalize = 8, kStrSwapcase = 9, kStrDowncaseBang = 10,
                kStrUpcaseBang = 11, kStrCapitalizeBang = 12, kStrSwapcaseBang = 13;
// byteslice, index, rindex and find_index (enum mrbbc_str_idx).
constexpr int kStrByteslice = 0, kStrIndex = 1, kStrRindex = 2, kStrFindIndex = 3;
// center, ljust and rjust (enum mrbbc_str_just): one argument (the width) or two (the width and a pad String).
constexpr int kStrCenter = 0, kStrLjust = 1, kStrRjust = 2;
// The metaprogramming declarations (enum mrbbc_metadef): alias_method, module_function and private_class_method.
constexpr int kMetaAlias = 0, kMetaModuleFunc = 1, kMetaPrivateClass = 2;
// The kinds of a class_eval site (mrbbc_eval_blk's kind): class_eval and module_eval (the block gets the receiver), class_exec
// and module_exec (the block gets the call's arguments).
constexpr int kEvalClass = 0, kEvalClassExec = 1;
// The class-or-module reflection builtins (enum mrbbc_mod_query): method_defined? and const_defined?.
constexpr int kModMethodDefined = 0, kModConstDefined = 1;
// The one-argument reflection methods (enum mrbbc_reflection): is_a? and kind_of?, respond_to? and instance_of?.
constexpr int kRIsA = 0, kRRespondTo = 1, kRInstanceOf = 2;
// The one-argument methods of a Regexp or a MatchData (enum mrbbc_regex): =~, ===, match? and match.
constexpr int kRxMatchOp = 0, kRxEqq = 1, kRxMatchP = 2, kRxMatch = 3;


// What a function lowers: the main program, a method body (its argv and blk parameters) or a block body (its argv, argc
// and the frame it was made in).
enum class Kind { Main, Method, Block, Class };

std::string num(long long v) { return std::to_string(v); }

// A label of an instruction, by its byte offset in the iseq.
std::string lbl(std::size_t pc) { return "\"pc" + std::to_string(pc) + "\""; }

// Array arguments that do not escape (vargs_body, vargs_sites; docs/notes/mrbbc-pathb.md, "Array arguments read by
// index"). The most items a fused literal array argument has: a callee's slot of a parameter that it indexes with a
// register or a negative constant keeps this many.
constexpr unsigned kVargsCap = 8;
// A method body's parameters that a self call may pass as runs of values instead of arrays: a required parameter, at
// most the 14th, that the body only reads as the receiver of a GETIDX or GETIDX0 and never writes.
struct VargsBody {
  bool done = false;
  std::map<unsigned, unsigned> caps;  // a parameter (its register, its argv position) -> the items its slot keeps
  struct Use {
    unsigned param = 0;
    bool konst = false;  // the index is the constant k (a LOADI right before the GETIDX, or GETIDX0's 0)
    long long k = 0;
  };
  std::map<std::size_t, Use> uses;  // a GETIDX or GETIDX0 that reads an item of such a parameter, by pc
  // a parameter passed on whole to a call whose methods take it as values (vargs_pass): the call's pc -> its argv
  // position -> the parameter
  std::map<std::size_t, std::map<unsigned, unsigned>> passes;
};
// A self call that passes literal arrays as runs of values (vargs_sites): each fused argument's position, register,
// item count and the caller's slot of its items; ids are the methods of the name whose bodies take every one of them.
struct VargsArg {
  unsigned pos = 0, reg = 0, n = 0;
  std::size_t array_idx = 0;
  std::string slot;
  int param = -1;  // a parameter of the caller passed on (vargs_pass): its slot "vargs" param, fused when its bit is set
  int vrest = -1;  // a rest parameter that is not made (vrest_pass_sites): R(rest), and the frame's first extra register
  unsigned vext = 0;
};
struct VargsCall {
  std::vector<VargsArg> args;
  std::set<int> ids;
  bool recv = false;  // a SEND (a receiver's call): the arrays not asked for are made in their registers too
};
struct VargsSites {
  std::map<std::size_t, VargsCall> calls;  // by the SSEND's index
  std::map<std::size_t, std::size_t> arrays;  // a fused ARRAY's index -> its SSEND's index
};
// Objects that do not escape (esc_prepare, esc_plan): what a method body does with what it is passed and what it returns.
// keeps holds the parameter positions (0 is self, then the positional parameters) that no use of the body lets escape
// statically (a use that may, through a call the lookup decides, bumps the escape epoch at run time); producer is set when
// a return may give an instance the body owns, which every return of the body then reports (mrbbc_esc_ret).
struct EscSummary {
  bool ok = false;  // the body is analyzed: no block, no catch table, only the opcodes esc_flow models
  std::set<unsigned> keeps;
  bool producer = false;
};
// An initialize that only sets instance variables from its required parameters (simple_init): names[i] = args[idx[i]].
struct SimpleInit {
  unsigned nparams = 0;
  std::vector<std::string> names;
  std::vector<unsigned> idx;
};
struct EscPlan;
struct StkPlan;  // objects kept on the stack (stk_plan)
// Blocks given to program methods that do not let them escape (pblk_body, pblk_sites; docs/notes/mrbbc-pathb.md, "Blocks
// given to program methods"). A method body that only yields its block or calls it through &b: its yields and calls by pc.
// Float block results (flt_blk): the kind of the inline loop that runs a block (IterKind, -1: none of sum, inject or map),
// whether the block takes the loop's request for its Float result, and whether it takes inject's accumulator unboxed as R1
struct FltBlk {
  int kind = -1;
  bool ret = false, fpin = false;
};

struct PblkBody {
  bool done = false, ok = false;
  std::set<std::size_t> yields;  // the BLKCALLs (each right after a BLKPUSH of the method's block)
  std::set<std::size_t> calls;   // the `b.call(args)` SENDs of a register that holds the &b parameter
  std::map<std::size_t, int> fwds;  // the SENDBs that pass &b on to a builtin iterator's name, by pc (its IterKind)
};
// A literal block given to a method of the program (SENDB or SSENDB right after the BLOCK): its closure is a record of the
// caller's C frame when the lookup finds one of ids, and moves to the heap for any other callee.
struct PblkSite {
  std::size_t block_pc = 0, call_pc = 0;
  unsigned reg = 0;   // the block register
  int bid = 0;        // the block's number (mrb_b<bid>)
  std::string name;
  std::set<int> ids;  // the methods of the name whose bodies keep no reference to the block (pblk_body)
  // a second entry's call that passes its block on (PblkBody::fwds): the receiver's register and the iterator's kind; the
  // record goes on to the methods of ids (their first entry: bodies that pass no block on) and to the runtime's iterator
  bool fwd = false;
  unsigned recv = 0;
  int kind = 0;
};
struct PblkState {
  std::map<const mrb::Irep *, PblkBody> bodies;
  std::map<const mrb::Irep *, std::map<std::size_t, PblkSite>> sites;  // a caller's sites, by the pc of the call
  std::map<int, std::set<int>> blocks;  // a method -> the blocks its sites pass it (the direct yields of mrb_m<n>_y)
  std::map<const mrb::Irep *, std::map<std::size_t, PblkSite>> fwd_sites;  // a second entry's calls that pass its block on
  int entry = -1;                       // the method whose second entry (mrb_m<n>_y) is being lowered
};
constexpr std::size_t kBlkRecBytes = 640;  // a record's slot (the runtime's MRBBC_BLK_REC_BYTES)
// Methods specialized by argument types (spec_call, spec_lower_entries; docs/notes/mrbbc-pathb.md, "Methods specialized by
// argument types"): a method's entries mrb_m<n>_t<k>, each its body lowered with the type facts (TyK) of its parameters
// seeded, made for the facts a call site proves of its arguments.
struct SpecState {
  std::map<const mrb::Irep *, long> bodies;              // spec_body's answers: the required parameters, or -1
  std::map<int, std::vector<std::vector<int>>> variants;  // a method -> its entries' facts, by k
  std::vector<std::pair<int, int>> pending;               // the entries (method, k) to lower
  const mrb::Irep *seed_irep = nullptr;                   // the body being lowered as an entry, and its parameters' facts
  std::map<std::uint32_t, int> seed;
  std::map<const mrb::Irep *, std::vector<std::pair<std::size_t, std::size_t>>> loops;  // spec_loops' answers
  std::size_t insns = 0;                                  // the instructions of the entries made so far
};

// The state shared by the functions of a module: the data items (string literals and symbol names), the methods (the
// child ireps that a TDEF defines) and the blocks (the child ireps that a BLOCK makes), numbered in the order they are
// found, the names the program defines, and the function definitions written so far.
struct Shared {
  std::set<const mrb::Irep *> pruned;            // the method bodies --prune-uncalled leaves out (prune_uncalled_bodies)
  std::set<std::string> native_names;            // the native methods' names (LowerOptions::native_methods)
  std::unique_ptr<GemLayers> gems;               // the mrbgem layers when a gem is out (LowerOptions::without_gems)
  std::set<std::string> program_syms;            // every symbol of the module's ireps (gem layers: names for dynamic sends)
  const std::vector<std::string> *dbg_filenames = nullptr;
  std::ostringstream data;                       // (data ...) items, written before the functions
  std::map<std::string, std::string> symbols;    // symbol name -> the data item holding its name
  std::map<std::string, int> sym_ids;            // LowerOptions::sym_ids: a name -> its number of first use (sym_arg)
  std::vector<std::string> sym_id_items;          // the data items by number of first use
  int ivar_ics = 0;                              // the inline-cache cells of the ivar sites (ivar_ic)
  std::map<const mrb::Irep *, int> method_ids;   // a method body -> its number (the function mrb_m<number>)
  std::vector<const mrb::Irep *> methods;        // the method bodies by number
  std::map<const mrb::Irep *, unsigned> multi_ret;  // multi_ret's answers (0: not such a body)
  std::map<const mrb::Irep *, bool> flt_ret;        // flt_ret's answers
  std::map<const mrb::Irep *, VargsBody> vargs;  // vargs_body's answers
  PblkState pb;                                  // blocks given to program methods (pblk_prepare)
  SpecState spec;                                // methods specialized by argument types (spec_call)
  std::map<const mrb::Irep *, std::string> method_names;  // a method body -> the name its TDEF gives (SUPER has no name operand)
  // A body's lexical class scope (cref), as "Outer::Inner" ("" at the top level): a class body's own name, and the scope
  // its methods and blocks are defined in. An unqualified constant reads the scopes innermost first (mrbbc_getconst_lex).
  std::map<const mrb::Irep *, std::string> lexical;
  std::vector<std::pair<std::string, std::string>> aliases;  // alias name -> original name (ALIAS)
  std::map<std::string, std::vector<int>> methods_named;  // a name -> the numbers of the method bodies its TDEFs give
  // The accessors attr_reader, attr_writer and attr_accessor define (attr_methods): a method number whose sh.methods entry
  // is nullptr -> its instance variable and whether it is the writer; and the methods each such call defines, by its site
  // (the class body and the pc), as (name, number, writer).
  std::map<int, std::pair<std::string, bool>> accessors;
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::tuple<std::string, int, bool>>> attr_sites;
  // the Struct.new calls of literal member names, by their site: each member's name and the numbers of its reader and writer
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::tuple<std::string, int, int>>> struct_sites;
  // Class.new(superclass) { ... } and Struct.new(:a, ...) { ... } with a literal block, by their site (class_exec_site), and
  // those blocks (class blocks): the runtime runs one with the new class as self, as CRuby's class_eval of the block does, so
  // a def in it defines a method of the class, and a bare private, protected or public sets its default visibility
  std::set<std::pair<const mrb::Irep *, std::size_t>> class_exec_sites;
  // sends of union, escape and quote whose receiver is the constant Regexp (regexp_class_send): Regexp.union and
  // Regexp.escape (mrbbc_core_extra); any other receiver's (Array#union, CGI.escape) is an ordinary call
  std::set<std::pair<const mrb::Irep *, std::size_t>> regexp_class_sites;
  std::set<const mrb::Irep *> class_blocks;
  // the literal blocks of instance_eval and instance_exec calls (a receiver's or self's), by the call's name: a def in one
  // is a singleton method of self, the receiver (CRuby's cref there is the receiver's singleton class), when the program
  // defines no method of the call's name
  std::map<const mrb::Irep *, std::string> instance_blocks;
  // to_enum(:m, args).each { ... } and enum_for (enum_each_site): the each call, by its site -> the argument vector of the
  // to_enum call (a slot of the function, set at the to_enum) and its count
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::pair<std::string, std::string>> enum_each;
  // Data.define(:a, ...) of literal members (data_names), by its site: each member's name and its reader's number; its
  // literal block, if any, is a class block too
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::pair<std::string, int>>> data_sites;
  // X.class_eval { }, module_eval, class_exec, module_exec of a program class or module (a constant a CLASS or MODULE names,
  // or one a Class.new, Module.new, Struct.new or Data.define site sets) or of self in a class body or a class block, with a
  // literal block (eval_block_site): the site and its kind (kEval*). The block is a class block.
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> eval_sites;
  // the candidates collect finds (site, block, kind, receiver: "::" and a constant's name, or "" for self; the call's name), kept by
  // collect_define_methods when the program defines no method of the call's name and the constant names a program type
  std::vector<std::tuple<const mrb::Irep *, std::size_t, const mrb::Irep *, int, std::string, std::string>> eval_candidates;
  std::set<const mrb::Irep *> hash_subclass_bodies;  // the bodies of `class X < Hash` (core_class_scope)
  std::set<std::string> type_names;  // the classes and modules the program makes (CLASS, MODULE, and constants of the above)
  // obj.singleton_class.alias_method(new, old) and singleton_class.alias_method(new, old) (singleton_alias_site): the
  // singleton_class calls, which leave obj in their register, and the alias_method calls, an alias among obj's singleton
  // methods of names known at run time (mrbbc_alias_singleton_dyn), by their sites
  std::set<std::pair<const mrb::Irep *, std::size_t>> singleton_class_sites, singleton_alias_sites;
  // the other calls on such a singleton class (singleton_alias_site's kind, kSclRemove, kSclEval, kSclDefine), by their sites
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> singleton_calls;
  bool singleton_alias_dyn = false;
  // the with_index and each_with_index calls (with a block) that a blockless map, each, select, ... is fused into, by their
  // site: the kind of the blockless call (kWiMap, ...; see the fusion at its SEND0)
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> with_index_sites;
  // the blockless with_index calls of an each_char chain whose pairs a to_h makes a Hash of (`s.each_char.with_index.to_h`,
  // see the each_char check at its SEND0): lowered as the [char, index] pairs a blockless each_with_index gives
  std::set<std::pair<const mrb::Irep *, std::size_t>> char_index_sites;
  // The run-time accessors: attr_reader, attr_writer and attr_accessor whose names are known only at run time (a class body's
  // call of other arguments than literal symbols, or any such call in a block, as `names.each { |n| attr_reader n }`). Every
  // such reader is the one method number dyn_reader (every writer dyn_writer; -1 when the program has none), a body that
  // reads the instance variable the runtime's lookup found with it (mrbbc_attr_dyn, mrbbc_dyn_attr_call). A call of a name
  // the program does not define, that such an accessor may answer (dyn_attr_call), dispatches to them instead of being
  // refused. shadow is the names of the calls lowered as builtins without a lookup of the program's methods: the runtime
  // refuses a run-time accessor of one of those names (the data item mrbbc_dyn_shadow).
  int dyn_reader = -1, dyn_writer = -1;
  std::set<std::string> shadow;
  std::map<const mrb::Irep *, int> block_ids;    // a block body -> its number (the function mrb_b<number>)
  std::vector<const mrb::Irep *> blocks;         // the block bodies by number
  std::vector<const mrb::Irep *> classes;        // the class bodies (the children an EXEC runs) by number (mrb_k<number>)
  std::map<const mrb::Irep *, int> class_ids;    // a class body -> its number
  std::set<const mrb::Irep *> lambda_bodies;     // the bodies of LAMBDA: their RETURN_BLK is a return from the lambda (strict procs)
  // the literal blocks of a call (the BLOCK just before it fills the call's block register): `lambda { }`, and the
  // `define_method(name) { }` and `define_singleton_method(name) { }` calls (the block is the method's body); by the name called,
  // which the program must not define for the block to be that (checked where it is used)
  std::map<const mrb::Irep *, std::string> literal_block_of;
  std::set<const mrb::Irep *> sclass_bodies;     // the class bodies that a `class << obj` runs: their defs are singleton methods of self
  // the `class << self` bodies of a class (or module) body (SCLASS of a LOADSELF there): their lexical scope is the class's
  // name and "::<<", where their constants live (mrbbc_setconst_singleton; read by mrbbc_getconst_lex)
  std::set<const mrb::Irep *> sclass_self;
  std::set<const mrb::Irep *> top_blocks;        // the block bodies whose home is not a method (the main program or a class body)
  std::set<const mrb::Irep *> main_blocks;       // the block bodies whose home is the main program (a return from one leaves it)
  bool top_return = false;                       // a block of the main program has a RETURN_BLK (the main program takes it)
  bool uses_uri = false;                         // the program reads the constant URI or calls URI(...) (uri_method)
  std::map<const mrb::Irep *, const mrb::Irep *> block_method;  // a block body -> the method body it is made in (at any depth)
  std::set<const mrb::Irep *> method_blocks;     // the block bodies a method makes directly (their creator is the method)
  std::map<const mrb::Irep *, int> depth;        // a block body -> the number of blocks it is in (1: made by a non-block)
  std::map<const mrb::Irep *, const mrb::Irep *> creator;  // a block body -> the body whose BLOCK made it (its level-0 frame)
  std::map<const mrb::Irep *, const mrb::Irep *> frame_owner;  // a block body -> the body whose frame is its %4 (the home: the
                                                 // method, main program or class body its chain of blocks starts in)
  std::set<std::string> defined;                 // the names a TDEF of the program defines
  bool fitems = false;  // some function may store an operator's Float in an Array unboxed (Float items of Arrays: fitem_scan)
  std::set<std::string> const_names;             // the constants the program defines (CLASS, MODULE, SETCONST, SETMCNST)
  std::size_t unknown_const_recv = SIZE_MAX;     // the pc of a send whose receiver is a constant the program never defines
  std::string host_const_recv;                  // the host constant (File, Dir, IO, FileUtils, Process, Open3) the send's receiver is, or ""
  std::set<std::string> in_class;                // the names a TDEF defines in a class body (a method of a class)
  std::set<std::string> top;                     // the names a TDEF defines at the top level (methods of Object)
  std::map<std::string, std::vector<const mrb::Irep *>> top_methods;
  std::string functions;                         // the function definitions, the main program first
  int serial = 0;                                // makes the names of the string data items unique
  // the symbols and strings of the literal runs (lit_run), by their index in the module's table mrbbc_litnames
  std::vector<std::string> lit_names;
  std::map<std::string, int> lit_index;
  std::map<std::string, std::string> strings;    // a string literal's bytes -> its data item (string_data)
  std::set<int> heap_blocks;                     // the blocks whose frame is on the heap: the dispatcher enters them with their closure
  // define_method and define_singleton_method (mrbbc_define_method): every method they make is the one method number dm_id
  // (-1 when the program has no such call), a body that runs the block the lookup found with it (mrbbc_dm_call,
  // lower_dm_body); emit_method_branches adds it to every name. The literal blocks given to them (a BLOCK just before the
  // call) are method bodies: dm_bodies (their return leaves the method, as a lambda's; their parameters are bound and
  // checked as a method's), by the call's site in dm_sites. collect gathers the candidates (the call's name, which a program
  // method of that name makes an ordinary call) and the literal names, which lower_module makes names the program defines;
  // dm_dynamic is a call whose name the lowering does not see (the runtime then refuses a name it calls as a builtin,
  // mrbbc_dyn_shadow).
  int dm_id = -1;
  std::set<const mrb::Irep *> dm_bodies;
  std::map<std::pair<const mrb::Irep *, std::size_t>, const mrb::Irep *> dm_sites;
  std::vector<std::tuple<const mrb::Irep *, std::size_t, const mrb::Irep *, std::string>> dm_candidates;
  std::vector<std::pair<std::string, std::string>> dm_name_candidates;  // (the method's name, define_method or the singleton one)
  bool dm_dynamic = false;
  // a define_method or an alias_method of a name the lowering does not see: a send of a literal name the program does not
  // define looks it up at run time, as a name value (lower_send_family)
  bool dyn_names = false;
  // --trace-reflection (LowerOptions::trace_reflection, trace_reflection_sites): the reflective call sites of the method
  // bodies, by their irep and pc -> the body's method number and the site's path in it ("1.0": the irep is the body's child 1's
  // child 0; "": the body itself)
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::pair<int, std::string>> reflect_sites;
  // a send of the family with keyword arguments and a name known at run time calls the module's mrbbc_user_call_kw
  mutable bool user_call_kw = false;
  mutable bool find_and_call = false;
  mutable bool find_and_call_nb = false;
  mutable bool find_and_call_blk = false;
  // a Proc#arity, parameters or lambda? (or Method#arity, parameters) call: the parameter lists of the blocks and the methods
  // are data items (mrbbc_blk_shapes, mrbbc_meth_shapes; param_shapes_data)
  bool param_shapes = false;
  // Objects that do not escape (esc_prepare): the bodies' summaries, the simple initializers by method number, and whether a
  // new site reads their table (mrbbc_sinits, esc_sinit_data)
  std::map<const mrb::Irep *, EscSummary> esc;
  std::map<int, SimpleInit> sinits;
  bool sinit_used = false;
  // Objects kept on the stack (stk_prepare): the parameter positions of each body that a stack object may be passed at
  // (sealed), the bodies that may be passed one (they escape it before a call they cannot follow), and the new sites that
  // make their instance in a slot of the frame, by body
  std::map<const mrb::Irep *, std::set<unsigned>> stk_sealed;
  std::set<const mrb::Irep *> stk_callees;
  std::map<const mrb::Irep *, std::set<std::size_t>> stk_news;
  // Objects a callee makes in its caller's slot (sret_prepare): the news of each body that are its last act before a return
  // (they fill the slot the caller asked for), and the call sites, by body, whose returned instance is made in their slot
  std::map<const mrb::Irep *, std::set<std::size_t>> sret_news;
  std::map<const mrb::Irep *, std::set<std::size_t>> stk_srets;
  std::map<const mrb::Irep *, FltBlk> flt_blk;  // Float block results: flt_blk's answers
  // Float upvars kept in a private box (pvf_all): the locals of each body, and the blocks that give such a local's Float
  std::map<const mrb::Irep *, std::set<std::uint32_t>> pvf;
  std::map<const mrb::Irep *, bool> pvf_ret;
  bool pvf_done = false;
};

// An open-world module (LowerOptions::module_mode; docs/notes/nfcast-rb.md, "Several modules and run-time definitions"): its
// method and block numbers start at g_method_base and g_block_base, past those of the modules loaded before it into the same
// runtime, a send of a name it does not define is looked up at run time instead of refused, and a method number the lookup
// finds outside its own is another module's (or a native method's), which the runtime's dispatch runs
// (mrbbc_native_user_call). A closed program has both bases 0.
bool g_module_mode = false;
int g_method_base = 0, g_block_base = 0;
// The number of the next method or block body (its function is mrb_m<number> or mrb_b<number>), and the body of a number.
int next_method_id(const Shared &sh) { return g_method_base + static_cast<int>(sh.methods.size()); }
int next_block_id(const Shared &sh) { return g_block_base + static_cast<int>(sh.blocks.size()); }
int method_end(const Shared &sh) { return next_method_id(sh); }
const mrb::Irep *method_body(const Shared &sh, int id) { return sh.methods[static_cast<std::size_t>(id - g_method_base)]; }
void set_module_options(const LowerOptions &options) {
  g_module_mode = options.module_mode;
  g_method_base = options.module_mode ? options.method_base : 0;
  g_block_base = options.module_mode ? options.block_base : 0;
  if (g_method_base < 0 || g_block_base < 0 || g_method_base >= 16384)
    throw std::runtime_error("the module's method base is 0 to 16383 and its block base not negative");
}

// The state of one function's lowering: the fresh IR register numbers, the body, and the MV slots beyond the frame (their
// names and sizes in bytes). %0 is the ret parameter; a method has %1 the argument vector and %2 the block; a block has
// %1 the argument vector, %2 the argument count, %3 the frame it was made in and %4 its home (the frame of the method a
// `return` in it leaves), and a method has %4 the keyword flag (1 when the call gave keyword arguments). The registers are
// numbered from kFirstReg.
constexpr int kFirstReg = 6;
// The deepest block the lowering takes (the runtime's MRBBC_MAX_DEPTH: a closure keeps that many frames), and a block's
// function has %5 the disp array of its closure (the frames of its creators past the first, see mrbbc_block_nested).
constexpr long kMaxDepth = 16;
// The slot a BLOCK passes as its closure: unused, the runtime makes the closure on the heap (mrbbc_block).
// The size of the collector's record of a frame (mrbrt.h, MrbbcGCFrame, including alias dispatch context).
constexpr std::size_t kGcFrameBytes = 72;
// The registers past an irep's nregs that a frame keeps (see lower_irep).
constexpr unsigned kRegSlack = 3;

struct Ctx {
  std::function<std::string(std::size_t)> target;  // the label a jump to a pc uses at the current instruction (its region exits)
  Shared &sh;
  const mrb::Irep &irep;
  Kind kind;
  unsigned nregs;      // the frame's registers: the irep's, and any a TDEF writes past them (see lower_irep)
  std::size_t pc = 0;  // the instruction being lowered
  std::string given;   // the IR name of the count of optional parameters a method or a block was given (empty for the others)
  unsigned kdict = 0; // the register of the keyword hash (R(len+1)) of a body with keyword parameters, 0 for none
  bool heap = false;  // the frame is on the heap (mrbbc_gc_enter_heap, see root_frame): the closures it makes own it
  bool open_frame = false;  // the frame is on the stack, and a closure may outlive it (iter_open_frame: mrbbc_gc_leave_open)
  int next;            // the next fresh register number, past the frame's registers (set by the constructor)
  bool unwind_exit = false;  // a check jumps to the function's one unwind exit (emit_unwind_check, close_unwind_exit)
  // a method's bind that root_frame emits with its entry (mrbbc_method_enter_bind): the count register and the shape
  std::string enter_given;
  unsigned long enter_shape = 0;
  // a method whose returns give their values to the caller's registers when it asks (multi_ret): the long that root_frame
  // takes the request on entry (mrbbc_mret_take; nonzero: the caller asked)
  std::string mret;
  // a method that may return a Float unboxed (flt_ret): the long that root_frame takes the caller's request in
  // (mrbbc_fret_take); and the name of the call being lowered whose branches ask for one (lower_irep's fret_site)
  std::string fret, fret_name;
  std::string pvf_held;  // a register that holds a private Float box for a Float operator (lower_irep's pvf_upvar)
  bool fret_meth = false, fret_acc = false;  // its branches of a body ask (flt_ret), its accessors give
  // a method whose parameters a caller may pass as runs of values (vargs_body): the long mask of the argv positions the
  // caller fused, that root_frame takes on entry (mrbbc_vargs_take)
  std::string vmask;
  // a SEND whose array arguments a caller fused (vargs_sites) that lower_send's dispatch hands to emit_method_branches,
  // and whether it did (else emit_vargs_fallback makes the arrays)
  const VargsCall *vcall = nullptr;
  bool vcall_taken = false;
  // Unboxed Floats (lower_irep's float_unbox): when set, the Float result of the operator being lowered is not boxed but
  // left in the double register pend_d, with the bool pend_flag set (emit_flt_op)
  std::string pend_d, pend_flag;
  // Type facts (lower_irep's type_facts): what the operator being lowered knows of its left and right operands (a TyK;
  // 0 for nothing). Set around the lowering of ADD .. GE and ADDI .. SUBILV only, and read by emit_int_op, emit_word_op,
  // emit_flt_op and emit_binop_fast, which leave out the tag tests (and the runtime's path) that the facts decide.
  int ty_a = 0, ty_b = 0;
  // Loops versioned on their operands' types (ver_loops): the label the slow path of the + - * being lowered leaves to
  // (empty: none), set around a copy's operator whose result the facts take to be a small integer
  std::string ver_exit;
  // Rest parameters that do not escape (vrest_plan): the register of the splat a forwarding call being lowered passes the
  // count in (0: none), the frame's extra registers of the rest's elements, and whether emit_call_args took it
  unsigned vrest_x = 0, vrest_ext = 0;
  bool vrest_used = false;
  EscPlan *esc = nullptr;  // objects that do not escape: the plan of a method's body (esc_plan), read by the call sites' hooks
  StkPlan *stk = nullptr;  // objects kept on the stack: the plan of a method's body (stk_plan)
  // a method whose last new may fill its caller's slot (sret_news): the pointer root_frame takes the request in
  // (mrbbc_sret_take; NULL: not asked), and the pcs of those news
  std::string sret;
  std::set<std::size_t> sret_pcs;
  // Blocks given to program methods (pblk_*): the site of the call being lowered (taken by emit_method_branches) and whether
  // it was; in a second entry, the caller's frame and the block's number read from the record at entry; and the slots of
  // the function that are not roots (the records)
  const PblkSite *pb_site = nullptr;
  bool pb_taken = false;
  std::string pb_frame, pb_id;
  // Methods specialized by argument types (spec_site): the name of the call being lowered and its arguments' facts
  std::string spec_name;
  std::vector<int> spec_tys;
  std::ostringstream body;
  std::vector<std::pair<std::string, std::size_t>> slots;
  // slots of the function that the collector does not read, by name and size (iter_inline's disp, pblk's block records)
  std::vector<std::pair<std::string, std::size_t>> raw_slots;

  Ctx(Shared &s, const mrb::Irep &i, Kind k, unsigned frame_regs)
      : sh(s), irep(i), kind(k), nregs(frame_regs), next(kFirstReg + static_cast<int>(frame_regs)) {}

  void add_slot(const std::string &name, std::size_t bytes) { slots.emplace_back(name, bytes); }
  std::string fresh() { return "%" + std::to_string(next++); }
  // a name unique in the function, for the slots of a call that is lowered more than once (the candidates of a dynamic name)
  std::string uniq() { return "u" + std::to_string(next++); }
  void line(const std::string &s) { body << "  " << s << "\n"; }

  // The address of R(i): the frame's slot i, defined by the prologue as the register kFirstReg + i (the emitter names
  // registers by number only), checked against the irep's register count.
  std::string reg(unsigned i) const {
    if (i >= nregs) {
      throw std::runtime_error("malformed: register R(" + std::to_string(i) + ") at pc " + std::to_string(pc) +
                               " is past the frame's " + std::to_string(nregs) + " registers");
    }
    return "%" + std::to_string(kFirstReg + static_cast<int>(i));
  }
  // i when name is reg(i), else -1
  int reg_index(const std::string &name) const {
    for (unsigned i = 0; i < nregs; ++i) {
      if (name == reg(i)) return static_cast<int>(i);
    }
    return -1;
  }
};

// Objects that do not escape: the hooks of a call site (esc_send_hook, after the lookup) and of a new (esc_new_fast).
void esc_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n);
bool esc_new_fast(Ctx &c, unsigned a, unsigned n, unsigned k);
// Objects kept on the stack: the hook of a call site (stk_send_hook, after the lookup) and the slot of a new (stk_new_rec).
void stk_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, const std::string &argv);
std::string stk_new_rec(Ctx &c, unsigned a, unsigned n);
// Objects a callee makes in its caller's slot: the request of a branch that calls method m (sret_ask)
std::string sret_ask(Ctx &c, int m, const std::string &name);
void sret_setup(Ctx &c, const mrb::Irep &irep);
// Blocks given to program methods: the site emit_method_branches takes (pblk_take), the promotion before its branches
// (pblk_prelude), and the call of an asked method's second entry (pblk_call).
const PblkSite *pblk_take(Ctx &c, const std::string &name);
void pblk_prelude(Ctx &c, const PblkSite &s, const std::string &id, std::vector<int> ids, bool asked);
std::string pblk_call(const PblkSite *s, int m, const std::string &args, std::string call);
// Methods specialized by argument types: the call of method m's entry for the site's facts, or call (spec_call).
std::string spec_call(Ctx &c, int m, const std::string &name, const std::string &argc, const std::string &args,
                      std::string call);

// The value layout (LowerOptions::value_bytes, the runtime's MRBBC_VALUE; see mrbrt.h). 16: the tag byte at offset 0 and
// an int64 at offset 8. 8 or 4: a word, with small integers as (i << 1) | 1, false, nil and true as 0, 4 and 20 (CRuby's), and the
// other values (a symbol, an address) left to the runtime. Every access to a value's bits in the lowering goes through
// the helpers below.
int g_value_bytes = 8;
// The target's data model (LowerOptions::pointer_bytes): 8 (LP64) or 4 (ILP32). Under ILP32 a C long is 4 bytes, so the
// 64-bit integers of the lowering (a word of the 8-byte layout, the int64 of the 16-byte one) are long_long; long stays the
// C long that the runtime's prototypes take (counts, statuses, the argc of a method).
int g_pointer_bytes = 8;
bool g_no_ic = false;
bool g_shared_dispatch = false;
bool g_no_flt_inline = false;
// ENTER_INLINE (root_frame): a word-layout method with only required parameters binds its common call in its prologue.
bool g_enter_inline = true;
// SEND_IC_INLINE (emit_find_ic): a send site takes its inline cache's hit in place
bool g_send_ic_inline = true;
// the largest frame it unrolls (one store a register); a larger one calls mrbbc_method_enter_bind
constexpr unsigned long kEnterInlineMax = 64;
bool g_no_mul_inline = false;
bool g_sym_ids = false;
// report_refusals collects here instead of letting the first refusal end the module (nullptr: a refusal is thrown).
std::vector<std::string> *g_report = nullptr;
// Records a refusal of fname (the method's name when it has one) in report mode, or throws it.
void refuse_or_record(const std::string &fname, const std::string &name, const std::string &why) {
  if (g_report == nullptr) throw Refused(why);
  g_report->push_back(fname + (name.empty() ? "" : " (" + name + ")") + ": " + why);
}
std::size_t kV() { return static_cast<std::size_t>(g_value_bytes); }
std::string vsize() { return std::to_string(g_value_bytes); }
int kAlign() { return g_value_bytes == 4 ? 4 : 8; }
bool word_layout() { return g_value_bytes != 16; }
// The IR type of a word, and the small integers' range (the runtime's SMALL_MIN and SMALL_MAX).
std::string i64ty() { return g_pointer_bytes == 8 ? "long" : "long_long"; }
std::string wty() { return g_value_bytes == 4 ? "int" : i64ty(); }
long long small_max() { return (1LL << (g_value_bytes * 8 - 2)) - 1; }
long long small_min() { return -(1LL << (g_value_bytes * 8 - 2)); }
// The word of nil, false and true.
long long word_of_tag(int tag) { return tag == kTagFalse ? 0 : tag == kTagNil ? 4 : 20; }
std::string wconst(long long v) { return "(const " + wty() + " " + num(v) + ")"; }

// The word of a value, loaded into a fresh register (word layouts).
std::string load_word(Ctx &c, const std::string &addr) {
  std::string p = c.fresh(), w = c.fresh();
  c.line("(let " + p + " (ptr " + wty() + ") (offset " + addr + " 0))");
  c.line("(let " + w + " " + wty() + " (load " + wty() + " " + p + "))");
  return w;
}

// The tag byte of an address, loaded into a fresh register (the 16-byte layout).
std::string load_tag(Ctx &c, const std::string &addr) {
  std::string p = c.fresh(), t = c.fresh();
  c.line("(let " + p + " (ptr unsigned_char) (offset " + addr + " 0))");
  c.line("(let " + t + " unsigned_char (load unsigned_char " + p + "))");
  return t;
}

// A bool register: the tag register equals `tag`.
std::string tag_is(Ctx &c, const std::string &tag_reg, int tag) {
  std::string b = c.fresh();
  c.line("(let " + b + " bool (eq unsigned_char " + tag_reg + " (const unsigned_char " + num(tag) + ")))");
  return b;
}

// A bool register that is true when the word register w is a small integer (its low bit is set).
std::string word_is_int(Ctx &c, const std::string &w) {
  std::string m = c.fresh(), b = c.fresh();
  c.line("(let " + m + " " + wty() + " (and " + wty() + " " + w + " " + wconst(1) + "))");
  c.line("(let " + b + " bool (eq " + wty() + " " + m + " " + wconst(1) + "))");
  return b;
}

// Type facts (type_facts, above lower_irep): what the lowering has proved of a register's value before an instruction.
// kTySmall is a small integer (the layout's unboxed one: the low bit set in a word layout, the tag MRBBC_INT in layout 16),
// kTyInt any Integer (a small one, a boxed one or a Bignum), kTyFlt a Float. 0 (kTyNone) is nothing proved.
enum TyK : int { kTyNone = 0, kTyInt = 1, kTySmall = 2, kTyFlt = 3 };
bool ty_can_flt(int k) { return k == kTyNone || k == kTyFlt; }
bool ty_can_int(int k) { return k != kTyFlt; }
bool ty_num(int k) { return k != kTyNone; }

// The type facts of the operator being lowered, in c.ty_a and c.ty_b for the scope's life.
struct TyScope {
  Ctx &c;
  TyScope(Ctx &ctx, int a, int b) : c(ctx) {
    c.ty_a = a;
    c.ty_b = b;
  }
  ~TyScope() { c.ty_a = c.ty_b = kTyNone; }
  TyScope(const TyScope &) = delete;
  TyScope &operator=(const TyScope &) = delete;
};

// A condition of the lowered code that a type fact may decide at compile time: k is 0 (false), 1 (true) or 2 (the bool
// register r, tested at run time).
struct Cond {
  int k = 0;
  std::string r;
};
Cond cond_const(bool v) { return Cond{v ? 1 : 0, std::string()}; }
Cond cond_reg(const std::string &r) { return Cond{2, r}; }
Cond cond_and(Ctx &c, const Cond &a, const Cond &b) {
  if (a.k == 0 || b.k == 0) return cond_const(false);
  if (a.k == 1) return b;
  if (b.k == 1) return a;
  const std::string r = c.fresh();
  c.line("(let " + r + " bool (const bool 0))");
  c.line("(if " + a.r + " (then (set " + r + " " + b.r + ")))");
  return cond_reg(r);
}

// A bool register that is true when the value is nil.
std::string is_nil(Ctx &c, const std::string &addr) {
  if (!word_layout()) return tag_is(c, load_tag(c, addr), kTagNil);
  std::string w = load_word(c, addr), b = c.fresh();
  c.line("(let " + b + " bool (eq " + wty() + " " + w + " " + wconst(word_of_tag(kTagNil)) + "))");
  return b;
}

// A bool register that is true when the value is falsy (nil or false: tags 0 and 1, the words 4 and 0).
std::string falsy(Ctx &c, const std::string &addr) {
  std::string f = c.fresh();
  if (word_layout()) {
    std::string w = load_word(c, addr), m = c.fresh();
    c.line("(let " + m + " " + wty() + " (and " + wty() + " " + w + " " + wconst(-5) + "))");
    c.line("(let " + f + " bool (eq " + wty() + " " + m + " " + wconst(0) + "))");
    return f;
  }
  std::string t = load_tag(c, addr);
  c.line("(let " + f + " bool (lt.u unsigned_char " + t + " (const unsigned_char 2)))");
  return f;
}

// A bool register that is true when the value is truthy (every other value).
std::string truthy(Ctx &c, const std::string &addr) {
  std::string f = c.fresh();
  if (word_layout()) {
    std::string w = load_word(c, addr), m = c.fresh();
    c.line("(let " + m + " " + wty() + " (and " + wty() + " " + w + " " + wconst(-5) + "))");
    c.line("(let " + f + " bool (ne " + wty() + " " + m + " " + wconst(0) + "))");
    return f;
  }
  std::string t = load_tag(c, addr);
  c.line("(let " + f + " bool (le.u unsigned_char (const unsigned_char 2) " + t + "))");
  return f;
}

// dst = nil, false or true (the tag kTagNil, kTagFalse or kTagTrue).
void store_tag(Ctx &c, const std::string &dst, int tag) {
  std::string p = c.fresh();
  if (word_layout()) {
    c.line("(let " + p + " (ptr " + wty() + ") (offset " + dst + " 0))");
    c.line("(store " + wty() + " " + p + " " + wconst(word_of_tag(tag)) + ")");
    return;
  }
  c.line("(let " + p + " (ptr unsigned_char) (offset " + dst + " 0))");
  c.line("(store unsigned_char " + p + " (const unsigned_char " + num(tag) + "))");
}

// The stores of nil into the registers regs (live_clears), as statements to put in a (then ...) or on lines of their own.
std::string nil_stores(Ctx &c, const std::vector<unsigned> &regs) {
  std::string s;
  for (unsigned r : regs) {
    const std::string p = c.fresh();
    if (word_layout()) {
      s += " (let " + p + " (ptr " + wty() + ") (offset " + c.reg(r) + " 0))\n  (store " + wty() + " " + p + " " +
           wconst(word_of_tag(kTagNil)) + ")\n ";
    } else {
      s += " (let " + p + " (ptr unsigned_char) (offset " + c.reg(r) + " 0))\n  (store unsigned_char " + p +
           " (const unsigned_char " + num(kTagNil) + "))\n ";
    }
  }
  return s;
}

// The int64 of a value: its address plus 8, loaded (the 16-byte layout).
std::string load_int(Ctx &c, const std::string &addr) {
  std::string p = c.fresh(), v = c.fresh();
  c.line("(let " + p + " (ptr " + i64ty() + ") (offset " + addr + " 8))");
  c.line("(let " + v + " " + i64ty() + " (load " + i64ty() + " " + p + "))");
  return v;
}

// dst = the integer register `value` (a long; the 16-byte layout).
void store_int(Ctx &c, const std::string &dst, const std::string &value) {
  store_tag(c, dst, kTagInt);
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr " + i64ty() + ") (offset " + dst + " 8))");
  c.line("(store " + i64ty() + " " + p + " " + value + ")");
}

// dst = the small integer in the word register r (word layouts; r is in the small range).
void store_small(Ctx &c, const std::string &dst, const std::string &r) {
  std::string t = c.fresh(), w = c.fresh(), p = c.fresh();
  c.line("(let " + t + " " + wty() + " (wshl " + wty() + " " + r + " " + wconst(1) + "))");
  c.line("(let " + w + " " + wty() + " (or " + wty() + " " + t + " " + wconst(1) + "))");
  c.line("(let " + p + " (ptr " + wty() + ") (offset " + dst + " 0))");
  c.line("(store " + wty() + " " + p + " " + w + ")");
}

// dst = the integer constant v: inline when the layout holds it, else a boxed integer made by the runtime.
void store_int_const(Ctx &c, const std::string &dst, long long v) {
  if (!word_layout()) {
    store_int(c, dst, "(const " + i64ty() + " " + num(v) + ")");
    return;
  }
  if (v < small_min() || v > small_max()) {
    c.line("(eval (call void &\"mrbbc_int_new\" " + dst + " (const long_long " + num(v) + ")))");
    return;
  }
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr " + wty() + ") (offset " + dst + " 0))");
  c.line("(store " + wty() + " " + p + " " + wconst(static_cast<long long>(static_cast<unsigned long long>(v) << 1) | 1) + ")");
}

// The slow path: the runtime does the whole operation.
void call_binop(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs) {
  // (Float upvars: a GETUPVAR's private box that the runtime's operator may hand to program code, a coerce)
  if (!c.pvf_held.empty()) c.line("(eval (call void &\"mrbbc_pvf_expose\" " + c.pvf_held + "))");
  // R[a] = R[a] OP R[a+1], the form of the VM's operators: one register (mrbbc_binop_at)
  const int ri = c.reg_index(lhs);
  if (ri >= 0 && dst == lhs && c.reg_index(rhs) == ri + 1) {
    c.line("(eval (call void &\"mrbbc_binop_at\" (const int " + num(op) + ") " + lhs + "))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_binop\" (const int " + num(op) + ") " + dst + " " + lhs + " " + rhs + "))");
}

// The fast path of emit_int_op in a word layout. Both operands are small integers (low bit set): a comparison compares
// the words (the tagging keeps the order); + and - work on the tagged words themselves, as miura1729/mruby's JIT adds the
// payloads and takes the overflow flag (OVERFLOW_CHECK_GEN's jno): with x = 2i+1 and y = 2j+1, x + (y-1) = 2(i+j)+1 and
// x - (y-1) = 2(i-j)+1, and the small range is the whole word, so the result is a small integer exactly when the wrapping
// operation does not overflow, which the signs tell (for a constant, whether the result moved the right way). * takes
// the integers out (an arithmetic shift) and is inline only for factors of at most half the word's bits, whose product
// cannot wrap, and the result is stored when it is in the small range. A result that is stored jumps to `done`; anything
// else falls through to the caller's slow path (the runtime makes a boxed integer, or raises the overflow error past 64
// bits). `cmp`, for a comparison, is set to its truth (Fused).
//
// An operand that the type facts prove a small integer (c.ty_a, c.ty_b) is not tested. With both proved, a comparison
// always takes this path; it returns true then (the caller emits no slow path), and false otherwise.
bool emit_word_op(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs_reg, long long imm,
                  const std::string &done, const std::string &cmp = std::string()) {
  const bool is_imm = rhs_reg.empty();
  const std::string w = wty();
  const std::string va = load_word(c, lhs);
  const std::string vb = is_imm ? std::string() : load_word(c, rhs_reg);
  // one test for the operands not proved small integers: the low bit of va & vb, of one of them, or none
  const bool test_a = c.ty_a != kTySmall, test_b = !is_imm && c.ty_b != kTySmall;
  std::string both = test_a ? va : vb;
  if (test_a && test_b) {
    both = c.fresh();
    c.line("(let " + both + " " + w + " (and " + w + " " + va + " " + vb + "))");
  }
  const bool open = test_a || test_b;
  if (open) c.line("(if " + word_is_int(c, both) + " (then");
  if (op == kOpAdd || op == kOpSub) {
    const char *wop = op == kOpAdd ? "wadd" : "wsub";
    std::string d, r = c.fresh(), ok = c.fresh();
    if (is_imm) {
      d = wconst(static_cast<long long>(static_cast<unsigned long long>(imm) << 1));
      c.line("(let " + r + " " + w + " (" + wop + " " + w + " " + va + " " + d + "))");
      // x + d grew when d > 0 and shrank when d < 0 (x - d the other way); it wrapped otherwise
      const bool grows = (op == kOpAdd) == (imm > 0);
      if (imm == 0) c.line("(let " + ok + " bool (const bool 1))");
      else c.line("(let " + ok + " bool (lt.s " + w + " " + (grows ? va + " " + r : r + " " + va) + "))");
    } else {
      d = c.fresh();
      c.line("(let " + d + " " + w + " (wsub " + w + " " + vb + " " + wconst(1) + "))");
      c.line("(let " + r + " " + w + " (" + wop + " " + w + " " + va + " " + d + "))");
      // overflow: for +, the result's sign differs from both operands'; for -, the operands' signs differ and the result's
      // differs from the minuend's
      std::string t1 = c.fresh(), t2 = c.fresh(), t3 = c.fresh();
      c.line("(let " + t1 + " " + w + " (xor " + w + " " + va + " " + r + "))");
      c.line("(let " + t2 + " " + w + " (xor " + w + " " + (op == kOpAdd ? d + " " + r : va + " " + d) + "))");
      c.line("(let " + t3 + " " + w + " (and " + w + " " + t1 + " " + t2 + "))");
      c.line("(let " + ok + " bool (le.s " + w + " " + wconst(0) + " " + t3 + "))");
    }
    std::string p = c.fresh();
    c.line("(if " + ok + " (then");
    c.line("(let " + p + " (ptr " + w + ") (offset " + dst + " 0))");
    c.line("(store " + w + " " + p + " " + r + ")");
    c.line("(goto " + done + ")))");
  } else if (op == kOpMul) {
    std::string x = c.fresh(), y = is_imm ? wconst(imm) : c.fresh(), r = c.fresh();
    c.line("(let " + x + " " + w + " (cshr " + w + " " + va + " " + wconst(1) + "))");
    if (!is_imm) c.line("(let " + y + " " + w + " (cshr " + w + " " + vb + " " + wconst(1) + "))");
    // the factors are kept within half the word's bits, so the product never overflows the word
    const long long half = 1LL << (g_value_bytes * 4 - 1);
    std::string go = c.fresh(), g1 = c.fresh(), g2 = c.fresh(), g3 = c.fresh();
    c.line("(let " + g1 + " bool (le.s " + w + " " + wconst(-half) + " " + x + "))");
    c.line("(let " + g2 + " bool (le.s " + w + " " + x + " " + wconst(half) + "))");
    c.line("(let " + g3 + " bool (le.s " + w + " " + wconst(-half) + " " + y + "))");
    c.line("(let " + go + " bool (le.s " + w + " " + y + " " + wconst(half) + "))");
    c.line("(if " + g1 + " (then) (else (set " + go + " (const bool 0))))");
    c.line("(if " + g2 + " (then) (else (set " + go + " (const bool 0))))");
    c.line("(if " + g3 + " (then) (else (set " + go + " (const bool 0))))");
    c.line("(if " + go + " (then");
    c.line("(let " + r + " " + w + " (wmul " + w + " " + x + " " + y + "))");
    std::string lo = c.fresh(), hi = c.fresh();
    c.line("(let " + lo + " bool (le.s " + w + " " + wconst(small_min()) + " " + r + "))");
    c.line("(let " + hi + " bool (le.s " + w + " " + r + " " + wconst(small_max()) + "))");
    c.line("(if " + lo + " (then (if " + hi + " (then");
    store_small(c, dst, r);
    c.line("(goto " + done + ")))))");
    c.line("))");
  } else {
    // comparisons: GT and GE swap the operands of LT and LE (the emitter has signed lt.s and le.s only)
    const std::string y = is_imm ? wconst(static_cast<long long>(static_cast<unsigned long long>(imm) << 1) | 1) : vb;
    const bool swap = op == kOpGt || op == kOpGe;
    const char *cop = (op == kOpLt || op == kOpGt) ? "lt.s" : "le.s";
    std::string r = c.fresh();
    c.line("(let " + r + " bool (" + cop + " " + w + " " + (swap ? y : va) + " " + (swap ? va : y) + "))");
    c.line("(if " + r + " (then");
    store_tag(c, dst, kTagTrue);
    c.line(") (else");
    store_tag(c, dst, kTagFalse);
    c.line("))");
    if (!cmp.empty()) c.line("(set " + cmp + " " + r + ")");
    c.line("(goto " + done + ")");
    if (!open) return true;
  }
  if (open) c.line("))");
  return false;
}

// Floats in the lowered code. A Float is a boxed double in the word layouts: an object (an 8-aligned, nonzero word) whose
// header's kind byte, 4 bytes before the object (offsetof(GCHdr, kind) == sizeof(GCHdr) - 4 for 4- and 8-byte
// pointers, which mrbrt.c checks), is GC_FLT. The lowered code reads it only where a word is a pointer (the word layouts
// whose value is as wide as a pointer: layout 8 on a 64-bit host, layout 4 on a 32-bit one).
constexpr int kGcFlt = 12;
bool flt_inline() { return !g_no_flt_inline && word_layout() && g_value_bytes == g_pointer_bytes; }

// A bool register: the word w (loaded from addr) is a Float. `x`, when the word is one, is set to its double.
std::string word_flt(Ctx &c, const std::string &addr, const std::string &w, const std::string &x) {
  const std::string wt = wty();
  std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), ok = c.fresh();
  c.line("(let " + ok + " bool (const bool 0))");
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  std::string pp = c.fresh(), p = c.fresh(), kp = c.fresh(), k = c.fresh(), is = c.fresh(), dp = c.fresh(), d = c.fresh();
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 0))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -4))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcFlt) + ")))");
  c.line("(if " + is + " (then");
  c.line("(let " + dp + " (ptr double) (offset " + p + " 0))");
  c.line("(let " + d + " double (load double " + dp + "))");
  c.line("(set " + x + " " + d + ") (set " + ok + " " + is + ")))))))");
  return ok;
}

// The double of a small integer word w.
std::string int_to_double(Ctx &c, const std::string &w) {
  std::string i = c.fresh(), d = c.fresh();
  c.line("(let " + i + " " + wty() + " (cshr " + wty() + " " + w + " " + wconst(1) + "))");
  c.line("(let " + d + " double (i2f double " + i + "))");
  return d;
}

// The Float result r of an operator into dst: boxed (mrbbc_flt_box), or left unboxed in c.pend_d with c.pend_flag set when
// the operator's result is unboxed (float_unbox in lower_irep); dst then keeps its old value, which the next reader does
// not read.
void flt_store(Ctx &c, const std::string &dst, const std::string &r) {
  if (!c.pend_d.empty()) {
    c.line("(set " + c.pend_d + " " + r + ") (set " + c.pend_flag + " (const bool 1))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_flt_box\" " + dst + " " + r + "))");
}

// An operand of a Float operator into the double x and the bool ok: a Float or a small integer word in addr.
void flt_operand(Ctx &c, const std::string &addr, const std::string &x, const std::string &ok) {
  const std::string w = load_word(c, addr);
  const std::string f = word_flt(c, addr, w, x);
  const std::string i = word_is_int(c, w);
  c.line("(if " + f + " (then (set " + ok + " (const bool 1))) (else (if " + i + " (then");
  const std::string d = int_to_double(c, w);
  c.line("(set " + x + " " + d + ") (set " + ok + " (const bool 1))))))");
}

// The double of the boxed Float whose word is in addr (a type fact proved it one: no test).
std::string flt_load(Ctx &c, const std::string &addr) {
  std::string pp = c.fresh(), p = c.fresh(), dp = c.fresh(), d = c.fresh();
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 0))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + dp + " (ptr double) (offset " + p + " 0))");
  c.line("(let " + d + " double (load double " + dp + "))");
  return d;
}

// The Float fast path of + - * / and the four orderings, after the integer one: a Float with a Float or an Integer, or an
// Integer with a Float (both classes' own operators, as the runtime's mrbbc_binop has them). The result is boxed by
// mrbbc_flt_box (a comparison stores true or false and sets `cmp`), and the code jumps to `done`. Anything else falls
// through to the caller's slow path. `rhs_reg` empty: the right operand is the immediate imm.
//
// The type facts (c.ty_a, c.ty_b) take out the tests they decide: a proved Float's double is loaded at once, a proved small
// integer is converted at once, and a proved Integer is not tested for a Float. Nothing is emitted when neither operand
// can be a Float. Returns true when the facts prove the path is always taken (a Float with a Float or a small integer):
// the caller then emits no slow path.
bool emit_flt_op(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs_reg, long long imm,
                 const std::string &done, const std::string &cmp) {
  if (!flt_inline()) return false;
  const bool is_imm = rhs_reg.empty();
  const int A = c.ty_a, B = is_imm ? kTySmall : c.ty_b;
  // the path runs for a Float with a Float or an Integer, or an Integer with a Float: one of them can be a Float
  if (!ty_can_flt(A) && !ty_can_flt(B)) return false;
  const std::string wt = wty();
  // the path always runs: a Float with a Float or a small integer, or a small integer with a Float
  const bool always = (A == kTyFlt && (B == kTyFlt || B == kTySmall)) || (A == kTySmall && B == kTyFlt);
  std::string x = c.fresh(), y = c.fresh(), ok = c.fresh();
  c.line("(let " + x + " double (i2f double (const " + wt + " 0)))");
  c.line("(let " + y + " double (i2f double (const " + wt + " 0)))");
  c.line("(let " + ok + " bool (const bool 0))");
  const std::string va = A == kTyFlt ? std::string() : load_word(c, lhs);
  // a Float on the left (with a Float or an Integer), and an Integer on the left (with a Float)
  const bool f_left = ty_can_flt(A), i_left = !is_imm && ty_can_int(A) && ty_can_flt(B);
  const std::string ia = i_left && A != kTySmall ? word_is_int(c, va) : std::string();
  bool open_f = false;
  if (f_left) {
    if (A == kTyFlt) {
      c.line("(set " + x + " " + flt_load(c, lhs) + ")");
    } else {
      const std::string fa = word_flt(c, lhs, va, x);
      c.line("(if " + fa + " (then");
      open_f = true;
    }
    if (is_imm) {
      std::string d = c.fresh();
      c.line("(let " + d + " double (i2f double (const " + wt + " " + num(imm) + ")))");
      c.line("(set " + y + " " + d + ") (set " + ok + " (const bool 1))");
    } else if (B == kTyFlt) {
      c.line("(set " + y + " " + flt_load(c, rhs_reg) + ") (set " + ok + " (const bool 1))");
    } else if (B == kTySmall) {
      c.line("(set " + y + " " + int_to_double(c, load_word(c, rhs_reg)) + ") (set " + ok + " (const bool 1))");
    } else {
      const std::string vb = load_word(c, rhs_reg);
      c.line("(if " + word_is_int(c, vb) + " (then");
      const std::string d = int_to_double(c, vb);
      c.line("(set " + y + " " + d + ") (set " + ok + " (const bool 1)))");
      if (B == kTyNone) {
        c.line("(else");
        const std::string fb = word_flt(c, rhs_reg, vb, y);
        c.line("(set " + ok + " " + fb + "))");
      }
      c.line(")");
    }
    if (open_f) c.line(")");
  }
  if (i_left) {
    // an Integer on the left, a Float on the right
    if (open_f) c.line("(else");
    if (A != kTySmall) c.line("(if " + ia + " (then");
    if (B == kTyFlt) {
      c.line("(set " + y + " " + flt_load(c, rhs_reg) + ")");
      c.line("(set " + x + " " + int_to_double(c, va) + ") (set " + ok + " (const bool 1))");
    } else {
      const std::string vb = load_word(c, rhs_reg);
      const std::string fb = word_flt(c, rhs_reg, vb, y);
      c.line("(if " + fb + " (then");
      const std::string d = int_to_double(c, va);
      c.line("(set " + x + " " + d + ") (set " + ok + " (const bool 1))))");
    }
    if (A != kTySmall) c.line("))");
    if (open_f) c.line(")");
  }
  if (open_f) c.line(")");
  if (!always) c.line("(if " + ok + " (then");
  if (op == kOpAdd || op == kOpSub || op == kOpMul || op == kOpDiv) {
    const char *fop = op == kOpAdd ? "fadd" : op == kOpSub ? "fsub" : op == kOpMul ? "fmul" : "fdiv";
    std::string r = c.fresh();
    c.line("(let " + r + " double (" + fop + " double " + x + " " + y + "))");
    flt_store(c, dst, r);
  } else {
    const bool swap = op == kOpGt || op == kOpGe;
    const char *cop = (op == kOpLt || op == kOpGt) ? "lt.f" : "le.f";
    std::string r = c.fresh();
    c.line("(let " + r + " bool (" + cop + " double " + (swap ? y : x) + " " + (swap ? x : y) + "))");
    c.line("(if " + r + " (then");
    store_tag(c, dst, kTagTrue);
    c.line(") (else");
    store_tag(c, dst, kTagFalse);
    c.line("))");
    if (!cmp.empty()) c.line("(set " + cmp + " " + r + ")");
  }
  c.line("(goto " + done + ")");
  if (!always) c.line("))");
  return always;
}

// Arrays in the lowered code: Array#[] and Array#[]= of an Integer index (GETIDX, GETIDX0, SETIDX) and Array#size and
// length run inline when the receiver is an Array (emit_ary_get, emit_ary_set, emit_ary_size), as the runtime's own fast
// paths in mrbbc_getidx, mrbbc_setidx and mrbbc_send0 do; anything else falls through to the caller's runtime call. An
// Array is an MAry (mrbrt_internal.h: long len, cap; MV *items) behind a GCHdr whose kind byte, 4 bytes before the object,
// is GC_ARY, and whose next byte holds the frozen bit (bit 1); mrbrt.c checks both. The word layouts read the object
// where a word is a pointer (as for the Floats, flt_inline). The 16-byte layout reads the tag byte and the address at
// offset 8 on an LP64 target, where the C long of the length is as wide as the int64 of the index.
constexpr int kGcAry = 2;
constexpr int kTagAry = 5;
bool ary_index_inline() { return word_layout() ? g_value_bytes == g_pointer_bytes : g_pointer_bytes == 8; }
// the IR type of an index and of an Array's length
std::string ary_ity() { return word_layout() ? wty() : i64ty(); }

// Opens `if` blocks that run when the value at addr is an Array, adding their count to `opened` (the caller closes each
// with "))"), and gives the MAry's address, a (ptr unsigned_char) register.
std::string open_if_ary(Ctx &c, const std::string &addr, int &opened) {
  std::string pp = c.fresh(), p = c.fresh();
  if (word_layout()) {
    const std::string wt = wty(), w = load_word(c, addr);
    std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), kp = c.fresh(), k = c.fresh(), is = c.fresh();
    // an object: an 8-aligned, nonzero word (not a small integer, a symbol, nil, false or true)
    c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
    c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
    c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
    c.line("(if " + al + " (then (if " + nz + " (then");
    c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 0))");
    c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
    c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -4))");
    c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
    c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcAry) + ")))");
    c.line("(if " + is + " (then");
    opened += 3;
    return p;
  }
  const std::string is = tag_is(c, load_tag(c, addr), kTagAry);
  c.line("(if " + is + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 8))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  opened += 1;
  return p;
}

// Opens an `if` block that runs when the value at addr is an Integer of the inline range (a small one in a word layout),
// adding it to `opened`, and gives the integer (of ary_ity()).
std::string open_if_index(Ctx &c, const std::string &addr, int &opened) {
  opened += 1;
  if (word_layout()) {
    const std::string it = ary_ity(), i = c.fresh(), w = load_word(c, addr);
    c.line("(if " + word_is_int(c, w) + " (then");
    c.line("(let " + i + " " + it + " (cshr " + it + " " + w + " " + wconst(1) + "))");
    return i;
  }
  c.line("(if " + tag_is(c, load_tag(c, addr), kTagInt) + " (then");
  return load_int(c, addr);
}

// The address of element i of the Array p when i is in range: a negative i counts from the end (i + len), as Array#[]
// and Array#[]= take it. Opens an `if` block that runs when it is in range, adding it to `opened`. `idx_const` is set for
// a constant index i >= 0 (GETIDX0's), which needs no adjustment.
std::string open_if_element(Ctx &c, const std::string &p, const std::string &i, bool idx_const, int &opened,
                            std::string *off_out = nullptr) {
  const std::string it = ary_ity();
  std::string lp = c.fresh(), len = c.fresh(), j = i, in = c.fresh();
  c.line("(let " + lp + " (ptr " + it + ") (offset " + p + " 0))");
  c.line("(let " + len + " " + it + " (load " + it + " " + lp + "))");
  if (!idx_const) {
    // i + (len when i < 0): the sign mask of i (an arithmetic shift) selects len
    std::string s = c.fresh(), adj = c.fresh();
    j = c.fresh();
    const int bits = word_layout() ? g_value_bytes * 8 - 1 : 63;
    c.line("(let " + s + " " + it + " (cshr " + it + " " + i + " (const " + it + " " + num(bits) + ")))");
    c.line("(let " + adj + " " + it + " (and " + it + " " + s + " " + len + "))");
    c.line("(let " + j + " " + it + " (wadd " + it + " " + i + " " + adj + "))");
  }
  // 0 <= j < len in one unsigned comparison
  c.line("(let " + in + " bool (lt.u " + it + " " + j + " " + len + "))");
  c.line("(if " + in + " (then");
  opened += 1;
  std::string ipp = c.fresh(), items = c.fresh(), off = c.fresh(), e = c.fresh();
  c.line("(let " + ipp + " (ptr (ptr unsigned_char)) (offset " + p + " " + num(2 * g_pointer_bytes) + "))");
  c.line("(let " + items + " (ptr unsigned_char) (load (ptr unsigned_char) " + ipp + "))");
  c.line("(let " + off + " " + it + " (wmul " + it + " " + j + " (const " + it + " " + vsize() + ")))");
  c.line("(let " + e + " (ptr unsigned_char) (offset " + items + " " + off + "))");
  if (off_out != nullptr) *off_out = off;
  return e;
}

void close_ifs(Ctx &c, int opened) {
  std::string s;
  for (int k = 0; k < opened; ++k) s += "))";
  c.line(s);
}

struct Unboxed;
void emit_ary_fitem(Ctx &c, const std::string &p, const std::string &e, const std::string &off, const Unboxed *give,
                    const std::string &done);

// dst = recv[idx] when recv is an Array and idx an Integer (in range: an index out of it gives nil, on the slow path),
// then a jump to `done`. `idx` empty: the index is the constant idx_const (>= 0, GETIDX0's 0).
void emit_ary_get(Ctx &c, const std::string &dst, const std::string &recv, const std::string &idx, long long idx_const,
                  const std::string &done, const Unboxed *give = nullptr, bool fitems = false) {
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  const std::string i = idx.empty() ? "(const " + ary_ity() + " " + num(idx_const) + ")" : open_if_index(c, idx, opened);
  std::string off;
  const std::string e = open_if_element(c, p, i, idx.empty(), opened, &off);
  if (fitems && flt_inline()) emit_ary_fitem(c, p, e, off, give, done);  // (Float items of Arrays)
  c.line("(copy " + vsize() + " " + dst + " " + e + ")");
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// recv[idx] = val when recv is an Array that is not frozen and idx an Integer in range, then a jump to `done` (an index
// past the end grows the Array, and a frozen one raises FrozenError: both on the slow path).
void emit_ary_set(Ctx &c, const std::string &recv, const std::string &idx, const std::string &val, const std::string &done) {
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  std::string fp = c.fresh(), f = c.fresh(), fm = c.fresh(), thawed = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -3))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 2)))");
  c.line("(let " + thawed + " bool (eq unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + thawed + " (then");
  ++opened;
  const std::string i = open_if_index(c, idx, opened);
  const std::string e = open_if_element(c, p, i, false, opened);
  c.line("(copy " + vsize() + " " + e + " " + val + ")");
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// dst = recv.size (or length) when recv is an Array, then a jump to `done`.
void emit_ary_size(Ctx &c, const std::string &dst, const std::string &recv, const std::string &done) {
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  const std::string it = ary_ity();
  std::string lp = c.fresh(), len = c.fresh();
  c.line("(let " + lp + " (ptr " + it + ") (offset " + p + " 0))");
  c.line("(let " + len + " " + it + " (load " + it + " " + lp + "))");
  if (word_layout()) store_small(c, dst, len);  // a length is in the small range
  else store_int(c, dst, len);
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// A register whose Float the operator that wrote it left unboxed (float_unbox in lower_irep): the double, and the bool
// that is set when it is there (otherwise the register holds the value, as always).
struct Unboxed {
  std::string d, flag;
};

// Float items of Arrays (docs/notes/mrbbc-pathb.md): an Array that a literal of the lowered code made and the runtime has not
// read since (the header's fitems bit, bit 4 of the byte after the kind; mrbrt.c's ary_flt_seen) may keep a Float item
// unboxed: the item is the word 8 (MRBBC_W_FLTIV) and its double is in MAry.fd, the field after items. The byte offset off
// of the item counts value words; a double is 8 bytes.
std::string ary_fd_addr(Ctx &c, const std::string &p, const std::string &off) {
  const std::string it = ary_ity(), fdp = c.fresh(), fd = c.fresh(), dp = c.fresh();
  std::string fo = off;
  if (g_value_bytes != 8) {
    fo = c.fresh();
    c.line("(let " + fo + " " + it + " (wmul " + it + " " + off + " (const " + it + " " + num(8 / g_value_bytes) + ")))");
  }
  c.line("(let " + fdp + " (ptr (ptr unsigned_char)) (offset " + p + " " + num(3 * g_pointer_bytes) + "))");
  c.line("(let " + fd + " (ptr unsigned_char) (load (ptr unsigned_char) " + fdp + "))");
  c.line("(let " + dp + " (ptr double) (offset " + fd + " " + fo + "))");
  return dp;
}

// Before the inline GETIDX copies the item at e of the Array p: an unboxed item is given to the reader when give is set (a
// Float operator reads the result: lower_irep's fidx_site), its double in give's pair with the flag set and dst left as it
// is, then a jump to done; otherwise it is boxed into its slot (mrbbc_ary_fbox), so this read and every later one give the
// same object.
void emit_ary_fitem(Ctx &c, const std::string &p, const std::string &e, const std::string &off, const Unboxed *give,
                    const std::string &done) {
  const std::string w = load_word(c, e), isf = c.fresh();
  c.line("(let " + isf + " bool (eq " + wty() + " " + w + " " + wconst(8) + "))");
  if (give == nullptr) {
    c.line("(if " + isf + " (then (eval (call void &\"mrbbc_ary_fbox\" " + p + " " + e + "))))");
    return;
  }
  c.line("(if " + isf + " (then");
  const std::string dp = ary_fd_addr(c, p, off), d = c.fresh();
  c.line("(let " + d + " double (load double " + dp + "))");
  c.line("(set " + give->d + " " + d + ") (set " + give->flag + " (const bool 1))");
  c.line("(goto " + done + ")))");
}

// recv[idx] = the Float an operator left unboxed in u (lower_irep's fset_site) when its flag is set, recv is an Array with
// the fitems bit and not the frozen one, and idx an Integer in range: the item becomes the word 8 and the double goes to
// MAry.fd (made by mrbbc_ary_fd at the first such store), then a jump to done. Otherwise the Float is boxed into val, the
// register the ordinary paths after this read.
void emit_ary_set_flt(Ctx &c, const std::string &recv, const std::string &idx, const std::string &val, const Unboxed &u,
                      const std::string &done) {
  c.line("(if " + u.flag + " (then");
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  std::string fp = c.fresh(), f = c.fresh(), fm = c.fresh(), ok = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -3))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 18)))");
  c.line("(let " + ok + " bool (eq unsigned_char " + fm + " (const unsigned_char 16)))");
  c.line("(if " + ok + " (then");
  ++opened;
  const std::string i = open_if_index(c, idx, opened);
  std::string off;
  const std::string e = open_if_element(c, p, i, false, opened, &off);
  const std::string wt = wty(), fwp = c.fresh(), fw = c.fresh(), none = c.fresh(), made = c.fresh();
  c.line("(let " + fwp + " (ptr " + wt + ") (offset " + p + " " + num(3 * g_pointer_bytes) + "))");
  c.line("(let " + fw + " " + wt + " (load " + wt + " " + fwp + "))");
  c.line("(let " + none + " bool (eq " + wt + " " + fw + " " + wconst(0) + "))");
  c.line("(if " + none + " (then (let " + made + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_ary_fd\" " + p +
         "))))");
  const std::string dp = ary_fd_addr(c, p, off), ep = c.fresh();
  c.line("(store double " + dp + " " + u.d + ")");
  c.line("(let " + ep + " (ptr " + wt + ") (offset " + e + " 0))");
  c.line("(store " + wt + " " + ep + " " + wconst(8) + ")");
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
  c.line("(eval (call void &\"mrbbc_flt_box\" " + val + " " + u.d + "))))");
}

// a fresh pair for a register's unboxed Float: the double and its flag, clear
Unboxed unboxed_pair(Ctx &c) {
  const Unboxed u{c.fresh(), c.fresh()};
  c.line("(let " + u.d + " double (i2f double (const " + wty() + " 0)))");
  c.line("(let " + u.flag + " bool (const bool 0))");
  return u;
}

// Floats returned unboxed (flt_ret): a RETURN's operand u that a Float operator left in a double is given to the caller
// when it asked (fret, the request taken on entry), else boxed into its register reg, as the return then reads it.
void emit_fret_give(Ctx &c, const std::string &fret, const std::string &reg, const Unboxed &u) {
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + fret + " (const long 0)))");
  c.line("(if " + u.flag + " (then (if " + asked + " (then (eval (call void &\"mrbbc_fret_give\" " + u.d +
         "))) (else (eval (call void &\"mrbbc_flt_box\" " + reg + " " + u.d + "))))))");
}

// after a call that asked for an unboxed Float (lower_irep's fret_site): the double and whether the callee gave one (else
// its register holds the value, as after any call)
Unboxed emit_fret_got(Ctx &c) {
  const Unboxed u{c.fresh(), c.fresh()};
  const std::string g = c.fresh();
  c.line("(let " + g + " long (call long &\"mrbbc_fret_got\"))");
  c.line("(let " + u.flag + " bool (ne long " + g + " (const long 0)))");
  const std::string sp = c.fresh(), dp = c.fresh();
  c.line("(let " + sp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_fret_slot\"))");
  c.line("(let " + dp + " (ptr double) (offset " + sp + " 0))");
  c.line("(let " + u.d + " double (load double " + dp + "))");
  return u;
}

// The start of R[a] = R[a] OP R[a+1] when an operand is unboxed (ua for R[a], ub for R[a+1]): when one is there, the
// other a Float or a small integer, the operator works on the doubles (its result boxed, or unboxed again: flt_store) and
// jumps to `done`. Otherwise the unboxed operands are boxed into their registers, and the ordinary lowering that follows
// runs on the registers.
void emit_unboxed_use(Ctx &c, int op, unsigned a, const Unboxed *ua, const Unboxed *ub, const std::string &cmp,
                      const std::string &done) {
  const std::string wt = wty();
  std::string any = c.fresh();
  c.line("(let " + any + " bool (const bool 0))");
  for (const Unboxed *u : {ua, ub}) {
    if (u != nullptr) c.line("(if " + u->flag + " (then (set " + any + " (const bool 1))))");
  }
  c.line("(if " + any + " (then");
  std::string x = c.fresh(), y = c.fresh(), okx = c.fresh(), oky = c.fresh();
  c.line("(let " + x + " double (i2f double (const " + wt + " 0)))");
  c.line("(let " + y + " double (i2f double (const " + wt + " 0)))");
  c.line("(let " + okx + " bool (const bool 0))");
  c.line("(let " + oky + " bool (const bool 0))");
  auto operand = [&](const Unboxed *u, unsigned r, const std::string &v, const std::string &ok) {
    if (u == nullptr) {
      flt_operand(c, c.reg(r), v, ok);
      return;
    }
    c.line("(if " + u->flag + " (then (set " + v + " " + u->d + ") (set " + ok + " (const bool 1))) (else");
    flt_operand(c, c.reg(r), v, ok);
    c.line("))");
  };
  operand(ua, a, x, okx);
  operand(ub, a + 1, y, oky);
  c.line("(if " + okx + " (then (if " + oky + " (then");
  if (op == kOpAdd || op == kOpSub || op == kOpMul || op == kOpDiv) {
    const char *fop = op == kOpAdd ? "fadd" : op == kOpSub ? "fsub" : op == kOpMul ? "fmul" : "fdiv";
    std::string r = c.fresh();
    c.line("(let " + r + " double (" + fop + " double " + x + " " + y + "))");
    flt_store(c, c.reg(a), r);
  } else {
    const bool swap = op == kOpGt || op == kOpGe;
    const char *cop = (op == kOpLt || op == kOpGt) ? "lt.f" : "le.f";
    std::string r = c.fresh();
    c.line("(let " + r + " bool (" + cop + " double " + (swap ? y : x) + " " + (swap ? x : y) + "))");
    c.line("(if " + r + " (then");
    store_tag(c, c.reg(a), kTagTrue);
    c.line(") (else");
    store_tag(c, c.reg(a), kTagFalse);
    c.line("))");
    if (!cmp.empty()) c.line("(set " + cmp + " " + r + ")");
  }
  c.line("(goto " + done + ")))))");
  if (ua != nullptr) c.line("(if " + ua->flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(a) + " " + ua->d + "))))");
  if (ub != nullptr) c.line("(if " + ub->flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(a + 1) + " " + ub->d + "))))");
  c.line("))");
}

// The slow path of a fused comparison (Fused below): the branch tests the value the runtime stored, as JMPIF would.
void set_cmp_from(Ctx &c, const std::string &cmp, const std::string &dst) {
  if (!cmp.empty()) c.line("(set " + cmp + " " + truthy(c, dst) + ")");
}

// A label past an operator's slow path, which its fast path jumps to (unique in the function: a fresh number).
std::string done_label(Ctx &c) { return "\"ok" + c.fresh().substr(1) + "\""; }

// The integer fast path of a binary operator on R[a] and an operand. `rhs_reg` is the address of the right operand
// (empty for an immediate). The fast path runs when every operand holds an integer (a small one, in a word layout).
//
// `known_rhs` (with an empty rhs_reg) is a register that holds the immediate already (KnownInts below): the fast path
// tests only the left operand and the slow path reads that register, so no slot is made for the immediate. `cmp`, for a
// comparison, is a bool register the code sets to the truth of the result (Fused below).
//
// The type facts (c.ty_a, c.ty_b) leave out what they decide: the integer path when an operand is a Float, the Float path
// when neither operand can be one, the tag test of a small integer, and the runtime's path when the inline one always runs.
void emit_int_op(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs_reg,
                 long long imm, const std::string &known_rhs = std::string(), const std::string &cmp = std::string()) {
  const bool is_imm = rhs_reg.empty();
  std::string rhs_addr = rhs_reg;
  std::string imm_slot;
  if (is_imm && !known_rhs.empty()) {
    rhs_addr = known_rhs;
  } else if (is_imm) {
    imm_slot = "$\"imm" + std::to_string(c.pc) + "\"";
    rhs_addr = imm_slot;
  }
  bool slot_made = false;
  // the immediate as a value, in its slot, for the slow path
  auto imm_value = [&] {
    if (imm_slot.empty()) return;
    if (!slot_made) c.add_slot("imm" + std::to_string(c.pc), kV());
    slot_made = true;
    store_int_const(c, imm_slot, imm);
  };
  // the slow path: the runtime does the whole operation
  auto slow = [&] {
    imm_value();
    call_binop(c, op, dst, lhs, rhs_addr);
    set_cmp_from(c, cmp, dst);
  };
  const int A = c.ty_a, B = is_imm ? kTySmall : c.ty_b;
  if (word_layout()) {
    const std::string done = done_label(c);
    bool always = false;
    if (A != kTyFlt && B != kTyFlt && !(g_no_mul_inline && op == kOpMul))
      always = emit_word_op(c, op, dst, lhs, rhs_reg, imm, done, cmp);
    if (!always) always = emit_flt_op(c, op, dst, lhs, is_imm ? std::string() : rhs_reg, imm, done, cmp);
    if (!always) slow();
    if (!always && !c.ver_exit.empty()) c.line(c.ver_exit);
    c.line("(label " + done + ")");
    return;
  }
  if (A == kTyFlt || B == kTyFlt) {
    slow();
    return;
  }
  const Cond oka = A == kTySmall ? cond_const(true) : cond_reg(tag_is(c, load_tag(c, lhs), kTagInt));
  const Cond okb = B == kTySmall ? cond_const(true) : cond_reg(tag_is(c, load_tag(c, rhs_reg), kTagInt));
  const Cond okc = cond_and(c, oka, okb);
  std::string ok = okc.r;
  if (okc.k != 2) {
    ok = c.fresh();
    c.line("(let " + ok + " bool (const bool " + num(okc.k) + "))");
  }

  // fast: x OP y on the integers; the result goes to dst (for comparisons, as a bool tag)
  c.line("(if " + ok + " (then");
  {
    std::string x = load_int(c, lhs);
    std::string y = is_imm ? "(const " + i64ty() + " " + num(imm) + ")" : load_int(c, rhs_addr);
    if (op == kOpAdd || op == kOpSub || op == kOpMul) {
      const char *cop = op == kOpAdd ? "cadd" : op == kOpSub ? "csub" : "cmul";
      if (g_value_bytes == 16) {
        // The checked ops abort on overflow, so with a 64-bit payload the operands are kept small enough that the
        // result fits (2^61 for + and -, 2^31 for *); anything else takes the runtime's bignum path.
        const long long half = op == kOpMul ? (1LL << 31) : (1LL << 61);
        const std::string g = c.fresh();
        c.line("(let " + g + " bool (const bool 1))");
        for (const std::string &v : {x, y}) {
          const std::string lo = c.fresh(), hi = c.fresh();
          c.line("(let " + lo + " bool (le.s " + i64ty() + " (const " + i64ty() + " " + num(-half) + ") " + v + "))");
          c.line("(let " + hi + " bool (le.s " + i64ty() + " " + v + " (const " + i64ty() + " " + num(half) + ")))");
          c.line("(if " + lo + " (then) (else (set " + g + " (const bool 0))))");
          c.line("(if " + hi + " (then) (else (set " + g + " (const bool 0))))");
        }
        c.line("(if " + g + " (then");
        std::string r = c.fresh();
        c.line("(let " + r + " " + i64ty() + " (" + cop + " " + i64ty() + " " + x + " " + y + "))");
        store_int(c, dst, r);
        c.line(") (else");
        imm_value();
        call_binop(c, op, dst, lhs, rhs_addr);
        c.line("))");
      } else {
        std::string r = c.fresh();
        c.line("(let " + r + " " + i64ty() + " (" + cop + " " + i64ty() + " " + x + " " + y + "))");
        store_int(c, dst, r);
      }
    } else {
      // comparisons: GT and GE swap the operands of LT and LE (the emitter has signed lt.s and le.s only)
      const bool swap = op == kOpGt || op == kOpGe;
      const char *cop = (op == kOpLt || op == kOpGt) ? "lt.s" : "le.s";
      std::string r = c.fresh();
      c.line("(let " + r + " bool (" + cop + " " + i64ty() + " " + (swap ? y : x) + " " + (swap ? x : y) + "))");
      c.line("(if " + r + " (then");
      store_tag(c, dst, kTagTrue);
      c.line(") (else");
      store_tag(c, dst, kTagFalse);
      c.line("))");
      if (!cmp.empty()) c.line("(set " + cmp + " " + r + ")");
    }
  }
  c.line(") (else");
  slow();
  c.line("))");
}

// R[a] = R[a] OP R[b]. + - * and the four comparisons have the integer fast path of emit_int_op; the others always call
// the runtime (EQ and NEQ are identity or content equality there, DIV floors and raises ZeroDivisionError).
// A binary operator of two registers, with the integer fast paths: emit_int_op's (+ - * and the orderings) and, in a word
// layout, == != & | ^ and >> of two small integers, which work on the tagged words themselves (equal integers have equal
// words; & and | keep the tag bit, ^ clears it; >> takes the integer out and shifts it by 0 up to the word's bits). The
// others, and any other operand, call mrbbc_binop.
//
// `known` is the value of rhs when the lowering knows it is a small integer constant (KnownInts): the fast path then
// tests only lhs and uses the constant, as miura1729/mruby's JIT skips the type guard of a register whose type its
// reginfo records. `cmp` is Fused's bool register for a comparison that a conditional jump tests next.
void emit_binop_fast(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs,
                     const long long *known = nullptr, const std::string &cmp = std::string()) {
  if (op == kOpAdd || op == kOpSub || op == kOpMul || op == kOpLt || op == kOpLe || op == kOpGt || op == kOpGe) {
    if (known != nullptr) emit_int_op(c, op, dst, lhs, "", *known, rhs, cmp);
    else emit_int_op(c, op, dst, lhs, rhs, 0, std::string(), cmp);
    return;
  }
  const bool word_op = op == kOpEq || op == kOpNeq || op == kOpAnd || op == kOpOr || op == kOpXor || op == kOpShr ||
                       op == kOpDiv || op == kOpMod;
  if (!word_layout() || !word_op) {
    call_binop(c, op, dst, lhs, rhs);
    set_cmp_from(c, cmp, dst);
    return;
  }
  const std::string w = wty();
  const bool k = known != nullptr;
  const std::string done = done_label(c);
  // the type facts: an operand proved a Float leaves out the integer path, one proved a small integer its test; with both
  // proved, ==, !=, &, | and ^ always take the inline path (`always`: no slow path)
  const bool test_a = c.ty_a != kTySmall, test_b = !k && c.ty_b != kTySmall;
  const bool open = test_a || test_b;
  bool always = false;
  if (c.ty_a != kTyFlt && (k || c.ty_b != kTyFlt)) {
    const std::string va = load_word(c, lhs);
    const std::string vb =
        k ? wconst(static_cast<long long>(static_cast<unsigned long long>(*known) << 1) | 1) : load_word(c, rhs);
    // one test for the operands not proved small integers: the low bit of va & vb (of va alone for a known constant)
    std::string both = test_a ? va : vb;
    if (test_a && test_b) {
      both = c.fresh();
      c.line("(let " + both + " " + w + " (and " + w + " " + va + " " + vb + "))");
    }
    if (open) c.line("(if " + word_is_int(c, both) + " (then");
    always = !open && (op == kOpEq || op == kOpNeq || op == kOpAnd || op == kOpOr || op == kOpXor);
    if (op == kOpEq || op == kOpNeq) {
      std::string r = c.fresh();
      c.line("(let " + r + " bool (" + (op == kOpEq ? "eq " : "ne ") + w + " " + va + " " + vb + "))");
      c.line("(if " + r + " (then");
      store_tag(c, dst, kTagTrue);
      c.line(") (else");
      store_tag(c, dst, kTagFalse);
      c.line("))");
      if (!cmp.empty()) c.line("(set " + cmp + " " + r + ")");
      c.line("(goto " + done + ")");
    } else if (op == kOpDiv || op == kOpMod) {
      // Integer#/ and #% floor (mruby's): the truncating quotient and remainder, moved down when the remainder's sign is
      // not the divisor's. A divisor of 0 (ZeroDivisionError) or -1 (the quotient of the smallest integer leaves the
      // range) takes the runtime's path. |q| <= |x| and |r| < |y| otherwise, so both are small integers.
      std::string x = c.fresh(), y = c.fresh(), g0 = c.fresh(), g1 = c.fresh(), q = c.fresh(), r = c.fresh();
      c.line("(let " + y + " " + w + " (cshr " + w + " " + vb + " " + wconst(1) + "))");
      c.line("(let " + g0 + " bool (ne " + w + " " + y + " " + wconst(0) + "))");
      c.line("(if " + g0 + " (then");
      c.line("(let " + g1 + " bool (ne " + w + " " + y + " " + wconst(-1) + "))");
      c.line("(if " + g1 + " (then");
      c.line("(let " + x + " " + w + " (cshr " + w + " " + va + " " + wconst(1) + "))");
      c.line("(let " + q + " " + w + " (cdiv " + w + " " + x + " " + y + "))");
      c.line("(let " + r + " " + w + " (crem " + w + " " + x + " " + y + "))");
      std::string nz = c.fresh(), sx = c.fresh(), neg = c.fresh();
      c.line("(let " + nz + " bool (ne " + w + " " + r + " " + wconst(0) + "))");
      c.line("(if " + nz + " (then");
      c.line("(let " + sx + " " + w + " (xor " + w + " " + r + " " + y + "))");
      c.line("(let " + neg + " bool (lt.s " + w + " " + sx + " " + wconst(0) + "))");
      std::string q1 = c.fresh(), r1 = c.fresh();
      c.line("(if " + neg + " (then");
      c.line("(let " + q1 + " " + w + " (wsub " + w + " " + q + " " + wconst(1) + "))");
      c.line("(let " + r1 + " " + w + " (wadd " + w + " " + r + " " + y + "))");
      c.line("(set " + q + " " + q1 + ") (set " + r + " " + r1 + ")))))");
      store_small(c, dst, op == kOpDiv ? q : r);
      c.line("(goto " + done + ")))))");
    } else if (op == kOpShr) {
      std::string y = c.fresh(), g1 = c.fresh(), g2 = c.fresh(), x = c.fresh(), r = c.fresh();
      c.line("(let " + y + " " + w + " (cshr " + w + " " + vb + " " + wconst(1) + "))");
      c.line("(let " + g1 + " bool (le.s " + w + " " + wconst(0) + " " + y + "))");
      c.line("(if " + g1 + " (then");
      c.line("(let " + g2 + " bool (lt.s " + w + " " + y + " " + wconst(g_value_bytes * 8 - 1) + "))");
      c.line("(if " + g2 + " (then");
      c.line("(let " + x + " " + w + " (cshr " + w + " " + va + " " + wconst(1) + "))");
      c.line("(let " + r + " " + w + " (cshr " + w + " " + x + " " + y + "))");
      store_small(c, dst, r);
      c.line("(goto " + done + ")))))");
    } else {
      std::string r = c.fresh(), p = c.fresh();
      if (op == kOpXor) {
        std::string t = c.fresh();
        c.line("(let " + t + " " + w + " (xor " + w + " " + va + " " + vb + "))");
        c.line("(let " + r + " " + w + " (or " + w + " " + t + " " + wconst(1) + "))");
      } else {
        c.line("(let " + r + " " + w + " (" + (op == kOpAnd ? "and " : "or ") + w + " " + va + " " + vb + "))");
      }
      c.line("(let " + p + " (ptr " + w + ") (offset " + dst + " 0))");
      c.line("(store " + w + " " + p + " " + r + ")");
      c.line("(goto " + done + ")");
    }
    if (open) c.line("))");
  }
  if (op == kOpDiv && !always) {
    if (k) always = emit_flt_op(c, op, dst, lhs, std::string(), *known, done, cmp);
    else always = emit_flt_op(c, op, dst, lhs, rhs, 0, done, cmp);
  }
  if (!always) {
    call_binop(c, op, dst, lhs, rhs);
    set_cmp_from(c, cmp, dst);
  }
  c.line("(label " + done + ")");
}

void emit_binary(Ctx &c, int op, unsigned a, unsigned b, const long long *known = nullptr,
                 const std::string &cmp = std::string()) {
  std::string dst = c.reg(a), lhs = c.reg(a), rhs = c.reg(b);
  emit_binop_fast(c, op, dst, lhs, rhs, known, cmp);
}

// R[a] = R[a] OP imm, with the immediate as the right operand.
void emit_immediate(Ctx &c, int op, unsigned a, long long imm) {
  std::string dst = c.reg(a), lhs = c.reg(a);
  emit_int_op(c, op, dst, lhs, "", imm);
}

// The target of a jump: the offset is relative to the end of the instruction, as the VM computes it.
std::size_t jump_target(const mrb::Insn &in, long long offset) {
  return in.pc + in.len + static_cast<std::size_t>(offset);
}

std::int16_t s16(std::uint32_t v) { return static_cast<std::int16_t>(static_cast<std::uint16_t>(v)); }

// The value of a bigint pool entry (codegen.c's new_litbint): the length byte, the base byte (negative for a negative
// number, so -10 is "-2147483648", which mruby writes for the INT32_MIN literal), then the digits in that base. Returns
// false when the value does not fit in 64 bits; LOADL makes those a runtime Bignum from the record (mrbbc_bigint_lit).
bool bigint_value(const mrb::Pool &k, std::int64_t &out) {
  if (k.s.size() < 2) return false;
  const std::size_t len = static_cast<unsigned char>(k.s[0]);
  const int signed_base = static_cast<signed char>(k.s[1]);
  const int radix = signed_base < 0 ? -signed_base : signed_base;
  if (radix < 2 || radix > 36 || k.s.size() != len + 2) return false;
  std::uint64_t mag = 0;
  for (std::size_t i = 2; i < k.s.size(); ++i) {
    const char ch = k.s[i];
    int d;
    if (ch >= '0' && ch <= '9') d = ch - '0';
    else if (ch >= 'a' && ch <= 'z') d = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'Z') d = ch - 'A' + 10;
    else return false;
    if (d >= radix) return false;
    if (mag > (UINT64_MAX - static_cast<std::uint64_t>(d)) / static_cast<std::uint64_t>(radix)) return false;
    mag = mag * static_cast<std::uint64_t>(radix) + static_cast<std::uint64_t>(d);
  }
  if (signed_base < 0) {
    if (mag > static_cast<std::uint64_t>(INT64_MAX) + 1) return false;
    out = mag == static_cast<std::uint64_t>(INT64_MAX) + 1 ? INT64_MIN : -static_cast<std::int64_t>(mag);
  } else {
    if (mag > static_cast<std::uint64_t>(INT64_MAX)) return false;
    out = static_cast<std::int64_t>(mag);
  }
  return true;
}

// The bytes of a string in the IR text form the emitter reads: printable ASCII as it is, \" and \\, and any other byte
// as three octal digits (the emitter's read_string takes exactly those escapes).
std::string ir_bytes(const std::string &s) {
  std::string out;
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += static_cast<char>(ch);
    } else if (ch >= 0x20 && ch < 0x7f) {
      out += static_cast<char>(ch);
    } else {
      char buf[8];
      std::snprintf(buf, sizeof buf, "\\%03o", static_cast<unsigned>(ch));
      out += buf;
    }
  }
  return out;
}

// A data item holding the bytes of s and a NUL: (data "NAME" (const (array N (const char))) (string "...")).
void add_data(Shared &sh, const std::string &name, const std::string &bytes) {
  sh.data << "(data \"" << name << "\" (const (array " << bytes.size() + 1 << " (const char))) (string \"" << ir_bytes(bytes)
          << "\\000\"))\n";
}

// The world dump's reflective sites (--trace-reflection; docs/notes/mrbbc-world-dump.md): the calls of these names with a
// name argument (the first argument, or the first element of a splat of arguments). bc2cpp's WorldDump (world_dump.rb,
// TRACED_REFLECTION) reads the same list: a site is a method body (its owner, name and whether it is a singleton method),
// the path from the body's irep to the irep holding the call, and the call's pc, which both read off the same bytecode.
const std::set<std::string> kTracedReflection = {"send", "__send__", "public_send", "method", "public_method",
                                                 "singleton_method", "instance_method", "public_instance_method",
                                                 "respond_to?"};

// A symbol's name, as a static string shared by every use of the symbol in the module.
std::string symbol_data(Shared &sh, const std::string &name) {
  auto it = sh.symbols.find(name);
  if (it != sh.symbols.end()) return it->second;
  std::string item = "mrbbc_sym" + std::to_string(sh.symbols.size());
  sh.symbols[name] = item;
  add_data(sh, item, name);
  return item;
}

// A name argument of a call that has a *_i form (sym_fn): the address of its string, or under --sym-ids its index into
// mrbbc_symtab. The index is a marker here (\001 never appears in IR text, ir_bytes escapes it); number_sym_ids renumbers
// the markers by use count, so the most used names get the smallest indexes (a 16-bit Thumb movs below 256).
std::string sym_arg(Shared &sh, const std::string &name) {
  const std::string item = symbol_data(sh, name);
  if (!g_sym_ids) return "@\"" + item + "\"";
  auto it = sh.sym_ids.find(name);
  if (it == sh.sym_ids.end()) {
    it = sh.sym_ids.emplace(name, static_cast<int>(sh.sym_id_items.size())).first;
    sh.sym_id_items.push_back(item);
  }
  return "(const int \001" + std::to_string(it->second) + "\001)";
}

// The runtime call that takes sym_arg's names.
std::string sym_fn(const std::string &fn) { return g_sym_ids ? fn + "_i" : fn; }

// A string literal's bytes as a data item, shared by every literal with the same bytes (the runtime copies or freezes it).
std::string string_data(Shared &sh, const std::string &bytes) {
  auto it = sh.strings.find(bytes);
  if (it != sh.strings.end()) return it->second;
  const std::string item = "mrbbc_str" + std::to_string(sh.serial++);
  sh.strings[bytes] = item;
  add_data(sh, item, bytes);
  return item;
}

// The index of a data item in mrbbc_litnames (lit_run's names).
int lit_name(Shared &sh, const std::string &item) {
  auto it = sh.lit_index.find(item);
  if (it != sh.lit_index.end()) return it->second;
  const int k = static_cast<int>(sh.lit_names.size());
  sh.lit_names.push_back(item);
  sh.lit_index[item] = k;
  return k;
}

// mrbbc_lit_run's opcodes (mrbrt.h's MRBBC_LIT_*, in the same order)
enum LitOp {
  MRBBC_LIT_END_, MRBBC_LIT_SYM_, MRBBC_LIT_I8_, MRBBC_LIT_I32_, MRBBC_LIT_NIL_, MRBBC_LIT_TRUE_, MRBBC_LIT_FALSE_, MRBBC_LIT_STR_,
  MRBBC_LIT_FSTR_, MRBBC_LIT_MOVE_, MRBBC_LIT_HASH_, MRBBC_LIT_ARRAY_, MRBBC_LIT_ARYPUSH_, MRBBC_LIT_HASHADD_,
  MRBBC_LIT_SETCONST_, MRBBC_LIT_SETCONST_OBJ_
};

// One def of a class body in a table call (mrbbc_def_table): its name, method number, argument counts and flags.
struct DefRow {
  std::string name;
  int id;
  long min, max;
  int flags;
};
// Whether a def fits a row of mrbbc_def_table's info (14-bit number, 2-bit flags, signed-byte counts).
bool def_row_fits(const DefRow &r) {
  return r.id >= 0 && r.id < 0x4000 && r.flags >= 0 && r.flags < 4 && r.min >= 0 && r.min < 128 && r.max >= -1 && r.max < 128;
}
// The operands of mrbbc_def_table for rows: a static array of the names' addresses and a data item of 4 bytes per
// row (the number and flags as a little-endian 16-bit word, then min and max). A boot-time loop over a table is smaller
// than a call per def.
std::string def_table(Shared &sh, const std::vector<DefRow> &rows) {
  const std::string n = std::to_string(sh.serial++);
  std::string info;
  std::ostringstream names;
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  names << "(global \"mrbbc_defn" << n << "\" (const (array " << rows.size() << " (ptr char))) " << rows.size() * pb << " " << pb
        << " (static) (init";
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const DefRow &r = rows[i];
    const unsigned w = static_cast<unsigned>(r.id) | static_cast<unsigned>(r.flags) << 14;
    info += static_cast<char>(w & 0xff);
    info += static_cast<char>(w >> 8);
    info += static_cast<char>(static_cast<signed char>(r.min));
    info += static_cast<char>(static_cast<signed char>(r.max));
    names << " (addr " << i * pb << " (ptr char) @\"" << symbol_data(sh, r.name) << "\" 0)";
  }
  names << "))\n";
  sh.data << names.str();
  add_data(sh, "mrbbc_defi" + n, info);
  return "@\"mrbbc_defn" + n + "\" @\"mrbbc_defi" + n + "\" (const long " + std::to_string(rows.size()) + ")";
}

// A static table of names (the mrbgem layers' tables, mrbbc_gem_tables): a constant array of the addresses of their
// strings, as def_table's. Its operand; empty for no names.
std::string gem_name_table(Shared &sh, const std::string &prefix, const std::vector<std::string> &names) {
  if (names.empty()) return "";
  const std::string item = prefix + std::to_string(sh.serial++);
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  std::ostringstream t;
  t << "(global \"" << item << "\" (const (array " << names.size() << " (ptr char))) " << names.size() * pb << " " << pb
    << " (static) (init";
  for (std::size_t i = 0; i < names.size(); ++i) t << " (addr " << i * pb << " (ptr char) @\"" << symbol_data(sh, names[i]) << "\" 0)";
  t << "))\n";
  sh.data << t.str();
  return "@\"" + item + "\"";
}

// A new inline-cache cell for an instance variable site (mrbbc_getiv_ic, mrbbc_setiv_ic): a zeroed static global of
// MRBBC_IVAR_IC_BYTES (48) bytes, its operand returned.
// A new inline-cache cell for a send site (mrbbc_find_ic): a zeroed static global of MRBBC_SEND_IC_BYTES (64, 80 in the 16-byte layout) bytes.
std::string send_ic(Shared &sh) {
  std::string item = "mrbbc_sendic" + std::to_string(sh.ivar_ics++);
  const std::string bytes = g_value_bytes == 16 ? "80" : "64";
  sh.data << "(global \"" << item << "\" (array " << bytes << " char) " << bytes << " 8 (static) (init (zero 0 " << bytes << ")))\n";
  return "@\"" + item + "\"";
}

// SEND_IC_INLINE: `id` (a new int) is mrbbc_find_ic's answer (finder 2, or 0) for recv at a site whose count is constant and that
// passes no keywords, its hit taken in place in a word layout with 8-byte pointers: the cell (SendIC, mrbrt.c) holds the
// method epoch's address, pending_alias_owner's, a flag that the cell's method sets no other pending value and was checked
// for this count, and its number. A hit is that flag, the epoch unchanged and the same receiver word; it clears the alias
// owner, as def_pending does. Anything else calls mrbbc_find_ic. --no-send-ic-inline calls it always.
void emit_find_ic(Ctx &c, const std::string &id, const std::string &recv, const std::string &name, const std::string &argc,
                  const std::string &kw, const std::string &ic, int finder = 2) {
  const std::string call = "(call int &\"mrbbc_find_ic\" (const int " + std::to_string(finder) + ") " + recv + " " + name + " " + argc + " " + kw + " " + ic + ")";
  if (!g_send_ic_inline || !word_layout() || g_pointer_bytes != 8 || argc.rfind("(const ", 0) != 0 || kw != "(const long 0)") {
    c.line("(let " + id + " int " + call + ")");
    return;
  }
  const long P = 8, W = g_value_bytes;
  const long fast_off = 2 * P, fid_off = 2 * P + 4, epoch_off = 2 * P + 8 + 2 * P, recv_off = (epoch_off + P + W - 1) / W * W;
  const std::string w = wty();
  const std::string hit = c.fresh(), fp = c.fresh(), f = c.fresh(), nz = c.fresh();
  c.line("(let " + id + " int (const int -1))");
  c.line("(let " + hit + " bool (const bool 0))");
  c.line("(let " + fp + " (ptr int) (offset " + ic + " " + std::to_string(fast_off) + "))");
  c.line("(let " + f + " int (load int " + fp + "))");
  c.line("(let " + nz + " bool (ne int " + f + " (const int 0)))");
  c.line("(if " + nz + " (then");
  const std::string epp = c.fresh(), ep = c.fresh(), cur = c.fresh(), sp = c.fresh(), snap = c.fresh(), now = c.fresh();
  c.line("  (let " + epp + " (ptr (ptr long)) (offset " + ic + " 0))");
  c.line("  (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  c.line("  (let " + cur + " long (load long " + ep + "))");
  c.line("  (let " + sp + " (ptr long) (offset " + ic + " " + std::to_string(epoch_off) + "))");
  c.line("  (let " + snap + " long (load long " + sp + "))");
  c.line("  (let " + now + " bool (eq long " + cur + " " + snap + "))");
  c.line("  (if " + now + " (then");
  const std::string rp = c.fresh(), rw = c.fresh(), same = c.fresh();
  c.line("    (let " + rp + " (ptr " + w + ") (offset " + ic + " " + std::to_string(recv_off) + "))");
  c.line("    (let " + rw + " " + w + " (load " + w + " " + rp + "))");
  const std::string vw = load_word(c, recv);
  c.line("    (let " + same + " bool (eq " + w + " " + rw + " " + vw + "))");
  c.line("    (if " + same + " (then");
  const std::string app = c.fresh(), ap = c.fresh(), ip = c.fresh(), iv = c.fresh();
  c.line("      (let " + app + " (ptr (ptr long)) (offset " + ic + " " + std::to_string(P) + "))");
  c.line("      (let " + ap + " (ptr long) (load (ptr long) " + app + "))");
  c.line("      (store long " + ap + " (const long 0))");
  c.line("      (let " + ip + " (ptr int) (offset " + ic + " " + std::to_string(fid_off) + "))");
  c.line("      (let " + iv + " int (load int " + ip + "))");
  c.line("      (set " + id + " " + iv + ")");
  c.line("      (set " + hit + " (const bool 1))))))))");
  const std::string r = c.fresh();
  c.line("(if " + hit + " (then) (else (let " + r + " int " + call + ") (set " + id + " " + r + ")))");
}


std::string ivar_ic(Shared &sh) {
  std::string item = "mrbbc_ivic" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << item << "\" (array 48 char) 48 8 (static) (init (zero 0 48)))\n";
  return "@\"" + item + "\"";
}

// GETIV at a site with the inline-cache cell ic (mrbbc_getiv_ic). In the word layouts the cell's hit is read here: self's
// word at offset 0, a nonzero epoch equal to the runtime's (through the pointer the cell keeps), and the value is the node's
// val; the offsets are the runtime's IvarIC and MIvar (mrbrt.c checks them). Anything else, and the 16-byte layout, calls.
// give: the reader is a Float operator (lower_irep's getiv_site, fret_site): an instance variable that holds an unboxed
// Float (MRBBC_W_FLTIV, "Floats across calls") gives its double (mrbbc_fret_give) and leaves dst. Otherwise such a node is
// read by the runtime's path, which boxes the Float into the node first.
void emit_getiv(Ctx &c, const std::string &ic, const std::string &dst, const std::string &self, const std::string &sym,
                bool give = false) {
  const std::string call = "(eval (call void &\"" + std::string(give && flt_inline() ? "mrbbc_getiv_ic_give" : "mrbbc_getiv_ic") +
                           "\" " + dst + " " + self + " " + sym + " " + ic + "))";
  if (!word_layout()) {
    c.line(call);
    return;
  }
  const long P = g_pointer_bytes, W = g_value_bytes;
  const long node_off = (W + P - 1) / P * P, epoch_off = node_off + P, eptr_off = node_off + 2 * P, val_off = (P + W - 1) / W * W;
  const std::string w = wty();
  const std::string sw = load_word(c, self);
  std::string cp = c.fresh(), cw = c.fresh(), same = c.fresh(), hit = c.fresh();
  c.line("(let " + hit + " bool (const bool 0))");
  c.line("(let " + cp + " (ptr " + w + ") (offset " + ic + " 0))");
  c.line("(let " + cw + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + same + " bool (eq " + w + " " + sw + " " + cw + "))");
  c.line("(if " + same + " (then");
  std::string sp = c.fresh(), snap = c.fresh(), nz = c.fresh();
  c.line("  (let " + sp + " (ptr long) (offset " + ic + " " + std::to_string(epoch_off) + "))");
  c.line("  (let " + snap + " long (load long " + sp + "))");
  c.line("  (let " + nz + " bool (ne long " + snap + " (const long 0)))");
  c.line("  (if " + nz + " (then");
  std::string epp = c.fresh(), ep = c.fresh(), cur = c.fresh(), now = c.fresh();
  c.line("    (let " + epp + " (ptr (ptr long)) (offset " + ic + " " + std::to_string(eptr_off) + "))");
  c.line("    (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  c.line("    (let " + cur + " long (load long " + ep + "))");
  c.line("    (let " + now + " bool (eq long " + cur + " " + snap + "))");
  c.line("    (if " + now + " (then");
  std::string np = c.fresh(), node = c.fresh(), vp = c.fresh(), v = c.fresh(), dp = c.fresh();
  c.line("      (let " + np + " (ptr (ptr unsigned_char)) (offset " + ic + " " + std::to_string(node_off) + "))");
  c.line("      (let " + node + " (ptr unsigned_char) (load (ptr unsigned_char) " + np + "))");
  c.line("      (let " + vp + " (ptr " + w + ") (offset " + node + " " + std::to_string(val_off) + "))");
  c.line("      (let " + v + " " + w + " (load " + w + " " + vp + "))");
  if (flt_inline()) {
    // (an unboxed Float: given to the reader, or read by the runtime, which boxes it)
    const std::string isf = c.fresh();
    c.line("      (let " + isf + " bool (eq " + w + " " + v + " (const " + w + " 8)))");
    if (give) {
      const std::string fp = c.fresh(), fd = c.fresh();
      c.line("      (if " + isf + " (then (let " + fp + " (ptr double) (offset " + node + " " + std::to_string(4 * P) + "))");
      c.line("        (let " + fd + " double (load double " + fp + ")) (eval (call void &\"mrbbc_fret_give\" " + fd + "))");
      c.line("        (set " + hit + " (const bool 1))))");
    }
    c.line("      (if " + isf + " (then) (else");
  }
  c.line("      (let " + dp + " (ptr " + w + ") (offset " + dst + " 0))");
  c.line("      (store " + w + " " + dp + " " + v + ")");
  c.line("      (set " + hit + " (const bool 1))" + std::string(flt_inline() ? "))" : "") + "))))))");
  c.line("(if " + hit + " (then) (else " + call + "))");
}

// SETIV at a site with the inline-cache cell ic (mrbbc_setiv_ic). In the word layouts the cell's hit is written here, as
// emit_getiv reads one: self's word at offset 0 and a nonzero epoch equal to the runtime's, and the value's word is stored in
// the node's val. A hit needs no check that self is still mutable: only mrbbc_setiv_ic fills a SETIV site's cell, after its
// check, and the runtime bumps the epoch when it freezes an object that has instance variables (freeze_object). Anything
// else, and the 16-byte layout, calls.
void emit_setiv(Ctx &c, const std::string &ic, const std::string &self, const std::string &sym, const std::string &val) {
  const std::string call = "(eval (call void &\"mrbbc_setiv_ic\" " + self + " " + sym + " " + val + " " + ic + "))";
  if (!word_layout()) {
    c.line(call);
    return;
  }
  const long P = g_pointer_bytes, W = g_value_bytes;
  const long node_off = (W + P - 1) / P * P, epoch_off = node_off + P, eptr_off = node_off + 2 * P, val_off = (P + W - 1) / W * W;
  const std::string w = wty();
  const std::string sw = load_word(c, self);
  std::string cp = c.fresh(), cw = c.fresh(), same = c.fresh(), hit = c.fresh();
  c.line("(let " + hit + " bool (const bool 0))");
  c.line("(let " + cp + " (ptr " + w + ") (offset " + ic + " 0))");
  c.line("(let " + cw + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + same + " bool (eq " + w + " " + sw + " " + cw + "))");
  c.line("(if " + same + " (then");
  std::string sp = c.fresh(), snap = c.fresh(), nz = c.fresh();
  c.line("  (let " + sp + " (ptr long) (offset " + ic + " " + std::to_string(epoch_off) + "))");
  c.line("  (let " + snap + " long (load long " + sp + "))");
  c.line("  (let " + nz + " bool (ne long " + snap + " (const long 0)))");
  c.line("  (if " + nz + " (then");
  std::string epp = c.fresh(), ep = c.fresh(), cur = c.fresh(), now = c.fresh();
  c.line("    (let " + epp + " (ptr (ptr long)) (offset " + ic + " " + std::to_string(eptr_off) + "))");
  c.line("    (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  c.line("    (let " + cur + " long (load long " + ep + "))");
  c.line("    (let " + now + " bool (eq long " + cur + " " + snap + "))");
  c.line("    (if " + now + " (then");
  const std::string vw = load_word(c, val);
  std::string np = c.fresh(), node = c.fresh(), vp = c.fresh();
  c.line("      (let " + np + " (ptr (ptr unsigned_char)) (offset " + ic + " " + std::to_string(node_off) + "))");
  c.line("      (let " + node + " (ptr unsigned_char) (load (ptr unsigned_char) " + np + "))");
  c.line("      (let " + vp + " (ptr " + w + ") (offset " + node + " " + std::to_string(val_off) + "))");
  c.line("      (store " + w + " " + vp + " " + vw + ")");
  c.line("      (set " + hit + " (const bool 1))))))))");
  c.line("(if " + hit + " (then) (else " + call + "))");
}

// A symbol that prints as :NAME with no quotes: an identifier, optionally ending in ?, ! or =.
bool plain_symbol(const std::string &s) {
  auto alpha = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; };
  auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
  if (s.empty() || !alpha(s[0])) return false;
  std::size_t i = 1;
  while (i < s.size() && (alpha(s[i]) || digit(s[i]))) ++i;
  if (i < s.size() && (s[i] == '?' || s[i] == '!' || s[i] == '=')) ++i;
  return i == s.size();
}

// An accessor's name as attr_reader takes it (mruby's mrb_iv_name_sym_p after the @): letters, digits, _ and non-ASCII bytes,
// not starting with a digit.
bool attr_ident(const std::string &s) {
  if (s.empty() || (s[0] >= '0' && s[0] <= '9')) return false;
  for (char ch : s) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (!(u == '_' || u >= 0x80 || (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z'))) return false;
  }
  return true;
}

// The method names of mruby's builtin classes (the runtime's list, sorted in strcmp order).
#include "../../tests/mrbbc/runtime/mrbbc_builtin_names.inc"

bool mruby_builtin_name(const std::string &name) {
  return std::binary_search(std::begin(mrbbc_builtin_names), std::end(mrbbc_builtin_names), name.c_str(),
                            [](const char *x, const char *y) { return std::strcmp(x, y) < 0; });
}

// Whether a run-time accessor (Shared::dyn_reader, dyn_writer) may answer a call of name with n arguments, k keyword pairs and
// has_blk: a reader of no arguments, or a writer (name=) of one, and no keywords or block. A builtin name of mruby is not
// taken: a call of one that the lowering does not run stays refused (it is more likely the builtin than an accessor).
bool dyn_attr_call(const Shared &sh, const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (k != 0 || has_blk || mruby_builtin_name(name)) return false;
  if (n == 0) return sh.dyn_reader >= 0 && attr_ident(name);
  if (n == 1)
    return sh.dyn_writer >= 0 && name.size() > 1 && name.back() == '=' && attr_ident(name.substr(0, name.size() - 1));
  return false;
}

// Whether a call no method of the name answers runs the receiver's method_missing (mrbbc_method_missing): the program
// defines one, and the call has no keyword arguments or block (those stay refused or NoMethodError).
bool method_missing_call(const Shared &sh, unsigned k, bool has_blk) {
  return k == 0 && !has_blk && sh.defined.count("method_missing") != 0;
}

// A global variable the runtime keeps for the program ($name, with a plain identifier after the $): not one of the special
// globals of mruby ($_, $DEBUG, $VERBOSE, ...) or the host's ($stdin, $stdout, $stderr, $0, $PROGRAM_NAME).
bool plain_global(const std::string &s) {
  static const char *const reserved[] = {"_", "DEBUG", "VERBOSE", "LOAD_PATH", "LOADED_FEATURES", "FILENAME",
                                         "PROGRAM_NAME", "stdin", "stdout", "stderr"};
  auto alpha = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; };
  auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
  if (s.size() < 2 || s[0] != '$' || !alpha(s[1])) return false;
  for (std::size_t i = 2; i < s.size(); ++i) {
    if (!alpha(s[i]) && !digit(s[i])) return false;
  }
  for (const char *r : reserved) {
    if (s.substr(1) == r) return false;
  }
  return true;
}

// The name of an operator method that a def may give (`def +(o)`): it prints as :+ with no quotes, as mruby's inspect does.
bool operator_symbol(const std::string &s) {
  static const char *const names[] = {"+",  "-",  "*",  "/",  "%",  "**", "==", "!=", "<",  "<=", ">", ">=", "<=>", "===",
                                      "!",  "~",  "&",  "|",  "^",  ">>", "<<", "[]", "[]=", "+@", "-@"};
  for (const char *n : names) {
    if (s == n) return true;
  }
  return false;
}

// The method of a SEND0 (no argument) the runtime implements, by its name (enum mrbbc_method); false for any other.
bool zero_arg_method(const std::string &name, int &code) {
  if (name == "__to_int") code = kMToInt;
  else if (name == "__svalue") code = kMSvalue;
  else if (name == "path") code = kMPath;
  else if (name == "hash") code = kMHash;
  else if (name == "to_s") code = kMToS;
  else if (name == "size") code = kMSize;
  else if (name == "bytesize") code = kMBytesize;
  else if (name == "b") code = kMBinary;
  else if (name == "begin") code = kMRangeBegin;
  else if (name == "end") code = kMRangeEnd;
  else if (name == "exclude_end?") code = kMRangeExclude;
  else if (name == "max") code = kMMax;
  else if (name == "length") code = kMLength;
  else if (name == "!") code = kMNot;
  else if (name == "inspect") code = kMInspect;
  else if (name == "first") code = kMFirst;
  else if (name == "last") code = kMLast;
  else if (name == "reverse") code = kMReverse;
  else if (name == "join") code = kMJoin;
  else if (name == "message") code = kMMessage;
  else if (name == "name") code = kMName;
  else if (name == "superclass") code = kMSuperclass;
  else if (name == "class") code = kMClass;
  else if (name == "frozen?") code = kMFrozen;
  else if (name == "freeze") code = kMFreeze;
  else if (name == "dup") code = kMDup;
  else if (name == "clone") code = kMClone;
  else if (name == "nil?") code = kMNilP;
  else if (name == "empty?") code = kMEmptyP;
  else if (name == "to_sym") code = kMToSym;
  else if (name == "intern") code = kMIntern;
  else if (name == "to_i") code = kMToI;
  else if (name == "ord") code = kMOrd;
  else if (name == "object_id") code = kMObjectId;
  else if (name == "source") code = kMSource;
  else if (name == "captures") code = kMCaptures;
  else if (name == "pre_match") code = kMPreMatch;
  else if (name == "post_match") code = kMPostMatch;
  else if (name == "abs") code = kMAbs;
  else if (name == "positive?") code = kMPositiveP;
  else if (name == "negative?") code = kMNegativeP;
  else if (name == "nonzero?") code = kMNonzeroP;
  else if (name == "to_a") code = kMToA;
  else if (name == "valid_encoding?") code = kMValidEncoding;
  else if (name == "ascii_only?") code = kMAsciiOnly;
  else if (name == "succ" || name == "next") code = kMSucc;
  else if (name == "id2name") code = kMId2name;
  else if (name == "encoding") code = kMEncoding;
  else if (name == "~") code = kMInvert;
  else if (name == "zero?") code = kMZeroP;
  else if (name == "to_f") code = kMToF;
  else if (name == "infinite?") code = kMInfiniteP;
  else if (name == "-@") code = kMUminus;
  else if (name == "nan?") code = kMNanP;
  else if (name == "truncate") code = kMTruncate;
  else if (name == "clear") code = kMClear;
  else if (name == "shift") code = kMShift;
  else if (name == "keys") code = kMKeys;
  else if (name == "values") code = kMValues;
  else if (name == "sort") code = kMSort;
  else if (name == "tally") code = kMTally;
  else if (name == "uniq") code = kMUniq;
  else if (name == "even?") code = kMEvenP;
  else if (name == "odd?") code = kMOddP;
  else if (name == "pop") code = kMPop;
  else if (name == "chr") code = kMChr;
  else if (name == "min") code = kMMin;
  else if (name == "minmax") code = kMMinmax;  // Array#minmax with no block: [min, max]
  else if (name == "flatten") code = kMFlatten;
  else if (name == "compact") code = kMCompact;
  else if (name == "chars") code = kMChars;
  else if (name == "bytes") code = kMBytes;
  else if (name == "+@") code = kMUplus;
  else if (name == "count") code = kMCount;
  else if (name == "current") code = kMCurrent;  // Thread.current
  else if (name == "stat") code = kMStat;        // GC.stat
  else if (name == "each_index") code = kMEachIndex;  // without a block: the Array of the indices
  else if (name == "bit_length") code = kMBitLength;
  else if (name == "split") code = kMSplit;           // no argument: awk-style, as split(" ")
  else if (name == "ancestors") code = kMAncestors;   // Module#ancestors (with the modules a class includes)
  else if (name == "invert") code = kMHashInvert;     // Hash#invert
  else if (name == "uniq!") code = kMUniqBang;
  // the parts of a Complex (and Numeric's of an Integer or a Float)
  else if (name == "real") code = kMReal;
  else if (name == "imaginary" || name == "imag") code = kMImag;
  else if (name == "conjugate" || name == "conj") code = kMConj;
  else if (name == "arg" || name == "angle" || name == "phase") code = kMArg;
  else if (name == "abs2") code = kMAbs2;
  else if (name == "rectangular" || name == "rect") code = kMRect;
  else if (name == "polar") code = kMPolar;
  else if (name == "real?") code = kMRealP;
  else if (name == "compare_by_identity") code = kMCompareByIdentity;
  else if (name == "sum") code = kMSum;               // String#sum (16 bits) and Array#sum of Integers
  else if (name == "__times_ary") code = kMTimesAry;  // a blockless Integer#times a map, each, ... consumes (OP_SEND0)
  else return false;
  return true;
}

// The one-argument String (and Array) builtins of a SEND (mrbbc_str_one, by its code): include?, delete_prefix,
// delete_suffix and their bang forms, partition, rpartition, casecmp, casecmp?, equal? and getbyte. False for any other
// name.
bool str1_method(const std::string &name, int &which) {
  if (name == "include?") which = kStrInclude;
  else if (name == "delete_prefix") which = kStrDelPrefix;
  else if (name == "delete_suffix") which = kStrDelSuffix;
  else if (name == "partition") which = kStrPartition;
  else if (name == "rpartition") which = kStrRpartition;
  else if (name == "casecmp") which = kStrCasecmp;
  else if (name == "casecmp?") which = kStrCasecmpP;
  else if (name == "equal?") which = kStrEqual;
  else if (name == "getbyte") which = kStrGetbyte;
  else if (name == "delete_prefix!") which = kStrDelPrefixBang;
  else if (name == "delete_suffix!") which = kStrDelSuffixBang;
  else if (name == "anybits?") which = kStrAnybits;
  else if (name == "allbits?") which = kStrAllbits;
  else if (name == "nobits?") which = kStrNobits;
  else if (name == "force_encoding") which = kStrForceEncoding;
  else if (name == "encode") which = kStrEncode;
  else if (name == "encode!") which = kStrEncodeBang;
  else return false;
  return true;
}

// The chomp-family methods (mrbbc_str_chomp, by its code): chomp, chomp!, chop and chop!. False for any other name.
bool str_chomp_method(const std::string &name, int &which) {
  if (name == "chomp") which = kStrChomp;
  else if (name == "chomp!") which = kStrChompBang;
  else if (name == "chop") which = kStrChop;
  else if (name == "chop!") which = kStrChopBang;
  else return false;
  return true;
}

// The mutating String builtins of no argument (mrbbc_str_mut, by its code): strip, lstrip, rstrip and the case mappings
// downcase, upcase, capitalize and swapcase, each with its bang form. False for any other name.
bool str_mut_method(const std::string &name, int &which) {
  if (name == "strip") which = kStrStrip;
  else if (name == "lstrip") which = kStrLstrip;
  else if (name == "rstrip") which = kStrRstrip;
  else if (name == "strip!") which = kStrStripBang;
  else if (name == "lstrip!") which = kStrLstripBang;
  else if (name == "rstrip!") which = kStrRstripBang;
  else if (name == "downcase") which = kStrDowncase;
  else if (name == "upcase") which = kStrUpcase;
  else if (name == "capitalize") which = kStrCapitalize;
  else if (name == "swapcase") which = kStrSwapcase;
  else if (name == "downcase!") which = kStrDowncaseBang;
  else if (name == "upcase!") which = kStrUpcaseBang;
  else if (name == "capitalize!") which = kStrCapitalizeBang;
  else if (name == "swapcase!") which = kStrSwapcaseBang;
  else return false;
  return true;
}

// The metaprogramming declarations of a self call in the main program or a class body (mrbbc_metadef, by its code):
// alias_method (exactly two arguments), module_function (any number) and private_class_method (at least one). False for
// any other name.
bool metadef_method(const std::string &name, int &which) {
  if (name == "alias_method") which = kMetaAlias;
  else if (name == "module_function") which = kMetaModuleFunc;
  else if (name == "private_class_method") which = kMetaPrivateClass;
  else return false;
  return true;
}

// byteslice, index, rindex and find_index (mrbbc_str_idx, by its code), one or two arguments. False for any other name.
bool str_idx_method(const std::string &name, int &which) {
  if (name == "byteslice") which = kStrByteslice;
  else if (name == "index") which = kStrIndex;
  else if (name == "rindex") which = kStrRindex;
  else if (name == "find_index") which = kStrFindIndex;
  else return false;
  return true;
}

// center, ljust and rjust (mrbbc_str_justify, by its code), one or two arguments. False for any other name.
bool str_just_method(const std::string &name, int &which) {
  if (name == "center") which = kStrCenter;
  else if (name == "ljust") which = kStrLjust;
  else if (name == "rjust") which = kStrRjust;
  else return false;
  return true;
}

// The one-argument reflection builtins of a class or module (mrbbc_mod_query, by its code): method_defined? and
// const_defined? (one or two arguments for the latter). False for any other name.
bool mod_query_method(const std::string &name, int &which) {
  if (name == "method_defined?") which = kModMethodDefined;
  else if (name == "const_defined?") which = kModConstDefined;
  else return false;
  return true;
}

// The reflection method of a SEND with one argument (is_a?, kind_of?, respond_to?, instance_of?); false for any other name.
bool reflection_method(const std::string &name, int &which) {
  if (name == "is_a?" || name == "kind_of?") which = kRIsA;
  else if (name == "respond_to?") which = kRRespondTo;
  else if (name == "instance_of?") which = kRInstanceOf;
  else return false;
  return true;
}

// The method of a SEND with one argument that mrbbc_regex_send runs (=~, ===, match? and match); false for any other name.
bool regex_method(const std::string &name, int &which) {
  if (name == "=~") which = kRxMatchOp;
  else if (name == "===" || name == "__case_eqq") which = kRxEqq;  // mruby's case/when tests with __case_eqq
  else if (name == "match?") which = kRxMatchP;
  else if (name == "match") which = kRxMatch;
  else return false;
  return true;
}


// The Hash and Array accessor builtin (mrbbc_acc_fn, enum mrbbc_access) of a SEND, by its name, with its code and its
// argument range (lo..hi positional arguments); false for any other name. fetch takes an optional default, delete one
// key, and [] one index or a beg/len pair (a block form of fetch and delete runs the block, so the caller refuses one;
// a block given to [] is ignored, as mruby's does). A splat call (n = 15) is refused by the caller, as are keywords.
constexpr int kAFetch = 0, kADelete = 1, kASlice = 2, kADrop = 3;
bool acc_method(const std::string &name, int &code, unsigned &lo, unsigned &hi) {
  if (name == "drop") {
    code = kADrop;
    lo = hi = 1;
  } else if (name == "fetch") {
    code = kAFetch;
    lo = 1, hi = 2;
  } else if (name == "delete") {
    code = kADelete;
    lo = hi = 1;
  } else if (name == "[]") {
    code = kASlice;
    lo = 1, hi = 2;
  } else {
    return false;
  }
  return true;
}

// The operator of a SEND with one argument (`a.+(b)`, which is the same as the opcode ADD when a is an integer).
bool binary_method(const std::string &name, int &op) {
  if (name == "+") op = kOpAdd;
  else if (name == "-") op = kOpSub;
  else if (name == "*") op = kOpMul;
  else if (name == "/") op = kOpDiv;
  else if (name == "==") op = kOpEq;
  else if (name == "!=") op = kOpNeq;
  else if (name == "<") op = kOpLt;
  else if (name == "<=") op = kOpLe;
  else if (name == ">") op = kOpGt;
  else if (name == ">=") op = kOpGe;
  else if (name == "**") op = kOpPow;
  else if (name == "%") op = kOpMod;
  else if (name == "&") op = kOpAnd;
  else if (name == "|") op = kOpOr;
  else if (name == "^") op = kOpXor;
  else if (name == "<=>") op = kOpCmp;
  else if (name == ">>") op = kOpShr;
  else return false;
  return true;
}

// Time's methods that the runtime answers by name (mrbbc_time_send), with n arguments and k keyword pairs: the class methods
// now, at, utc/gm and local/mktime, the instance methods (accessors, zone conversions, iso8601/xmlschema, strftime, floor and
// ceil with digits), and Process.clock_gettime(id, unit). Only now and at take keywords (in:). eql? is here too, for a Time and
// the builtin values (key_eql's comparison). The names other builtins
// lower already (to_s, inspect, to_i, to_f, hash, to_a, min, round, floor, ceil, Array#at's at(x), the operators) answer a
// Time in the runtime through those builtins.
bool time_method(const std::string &name, unsigned n, unsigned k) {
  if (n == 15) return false;
  if (name == "now") return n == 0 && k <= 1;
  if (name == "at") return n >= 1 && n <= 3 && k <= 1;
  if (k != 0) return false;
  if (name == "utc" || name == "gm" || name == "local" || name == "mktime") return n <= 8 || n == 10;
  if (name == "clock_gettime") return n == 2;
  if (n == 0) {
    static const char *const names[] = {
        "year", "month", "mon", "day", "mday", "hour", "sec", "usec", "tv_usec", "nsec", "tv_nsec", "tv_sec", "subsec", "wday",
        "yday", "zone", "utc_offset", "gmt_offset", "gmtoff", "utc?", "gmt?", "gmtime", "getutc", "getgm", "localtime",
        "getlocal", "iso8601", "xmlschema", "to_r", "sunday?", "monday?", "tuesday?", "wednesday?", "thursday?", "friday?",
        "saturday?", "dst?", "isdst", "ctime", "asctime", "to_time"};
    for (const char *t : names) {
      if (name == t) return true;
    }
    return false;
  }
  if (n == 1) {
    return name == "eql?" || name == "localtime" || name == "getlocal" || name == "iso8601" || name == "xmlschema" || name == "strftime" ||
           name == "floor" || name == "ceil";
  }
  return false;
}

// The arities of the builtins that exist on one builtin class only (mrbbc_arity_fail in the runtime): whether a count is outside
// the arity of the name.
bool builtin_arity_out(const std::string &name, long n) {
  struct Arity {
    const char *name;
    long lo, hi;  // hi -1: any number from lo
  };
  static const Arity table[] = {
      {"hash", 0, 0}, {"bytesize", 0, 0}, {"byteslice", 1, 2}, {"chomp", 0, 1}, {"ord", 0, 0}, {"rpartition", 1, 1},
      {"setbyte", 2, 2},  {"split", 0, 2},     {"strip", 0, 0}, {"join", 0, 1}, {"pop", 0, 1},
      {"include?", 1, 1}, {"fetch", 1, 2},     {"delete", 1, 1}, {"key", 1, 1}, {"ancestors", 0, 0}, {"truncate", 0, 1}};
  for (const Arity &a : table) {
    if (name == a.name) return n < a.lo || (a.hi >= 0 && n > a.hi);
  }
  return false;
}

// Methods of Object and Kernel that a self call may name. A self call to one of these is refused even when the program
// defines the name too: mruby calls the program's method only once its TDEF has run, and the call before it reaches the
// inherited one, which the runtime does not have. (size and length are not here: Object has neither, so a self call before
// the TDEF is a NoMethodError in mruby too, and the program's method is the only one a later call can reach.)
bool object_method(const std::string &name) {
  static const char *const names[] = {
      "to_s",  "inspect", "class", "p",         "puts",      "print",     "raise",  "new",
      "send",  "hash",    "freeze", "dup", "clone",  "method",    "methods",   "is_a?",     "kind_of?", "nil?",
      "respond_to?", "format", "sprintf", "loop", "lambda", "proc", "block_given?", "require", "initialize",
      "!",     "object_id", "instance_of?", "frozen?", "equal?", "eql?"};
  for (const char *n : names) {
    if (name == n) return true;
  }
  return false;
}

// R[a] = a new array of the n registers from src (ARRAY, ARRAY2). The sources are consecutive registers, so one call
// copies them into an array of the exact size (mrbbc_ary_lit, which reads them all before it writes R[a]).
void lower_array(Ctx &c, unsigned dst, unsigned src, unsigned n) {
  if (n == 0) {
    c.line("(eval (call void &\"mrbbc_ary_new\" " + c.reg(dst) + " (const long 0)))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_ary_lit\" " + c.reg(dst) + " " + c.reg(src) + " (const long " + num(n) + ")))");
}

// The number of a method body or a block body (the TDEF or BLOCK that names it has been collected).
int number_of(const std::map<const mrb::Irep *, int> &ids, const mrb::Irep &body, const char *what) {
  auto it = ids.find(&body);
  if (it == ids.end()) throw std::runtime_error(std::string("malformed: a ") + what + " body that is not collected");
  return it->second;
}

// The parameters of a function body, from its ENTER (vm.c's MRB_ASPEC_*, mruby 4.0's layout): the required (req), optional
// (opt), rest (rest, 0 or 1) and post (post) parameters fill R(1..len) in that order, len = req+opt+rest+post; with keyword
// parameters, or a `**` parameter (kdict, vm.c's MRB_ASPEC_KDICT: the kwrest local is the keyword hash register itself), the
// keyword hash is R(len+1); the block slot is R(len+kd+1). A `&nil` parameter (noblock, bit 23) is checked on entry. A body
// takes these. A block parameter (`&b`, bit 0) is taken too, as blk: a method's is the block value in its register
// (nil when none), a block's is refused (block_param_unread).
// Any other bit of the spec is not lowered and makes body_params return false, as does a body with no ENTER at pc 0.
struct Params {
  long req = 0, opt = 0, rest = 0, post = 0, kd = 0;
  bool kdict = false;    // a `**` parameter
  bool noblock = false;  // a `&nil` parameter
  bool blk = false;      // a `&b` parameter (its register is R(block_slot()))
  long len() const { return req + opt + rest + post; }
  long block_slot() const { return len() + kd + 1; }
};

bool body_params(const mrb::Irep &body, Params &p) {
  std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  if (insns.empty() || insns[0].pc != 0 || insns[0].op != mrb::OP_ENTER || insns[0].ext != 0) return false;
  const std::uint32_t aspec = insns[0].args[0];
  p.req = static_cast<long>((aspec >> 18) & 0x1f);
  p.opt = static_cast<long>((aspec >> 13) & 0x1f);
  p.rest = static_cast<long>((aspec >> 12) & 0x1);
  p.post = static_cast<long>((aspec >> 7) & 0x1f);
  p.kdict = ((aspec >> 1) & 0x1u) != 0;
  p.noblock = ((aspec >> 23) & 0x1u) != 0;
  p.blk = (aspec & 0x1u) != 0;
  p.kd = (static_cast<long>((aspec >> 2) & 0x1f) > 0 || p.kdict) ? 1 : 0;
  // no bit past NOBLOCK (bit 23). p is filled anyway, for report_refusals.
  return (aspec >> 24) == 0;
}

// A method's block lives in %2. Its parameter may be copied, called or forwarded, but unsupported reads of a
// holding register must still be refused. Call symbols and argument counts are metadata, not register reads.
const std::string &sym_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc);

struct BlockRegisters {
  std::set<std::uint32_t> may, must;
};
using BlockFlow = std::map<std::size_t, BlockRegisters>;

// Forwarding may substitute %2 only when every incoming path carries the original block.
BlockFlow block_flow(const mrb::Irep &body, const Params &p) {
  const auto insns = mrb::decode_iseq(body);
  BlockFlow flow;
  if (!p.blk || insns.empty()) return flow;
  std::map<std::size_t, std::size_t> index;
  for (std::size_t i = 0; i < insns.size(); ++i) index[insns[i].pc] = i;
  flow[0] = {{static_cast<std::uint32_t>(p.block_slot())}, {static_cast<std::uint32_t>(p.block_slot())}};
  std::vector<std::size_t> work = {0};
  for (std::size_t cursor = 0; cursor < work.size(); ++cursor) {
    const auto &in = insns[index.at(work[cursor])];
    const BlockRegisters before = flow.at(in.pc);
    BlockRegisters out = before;
    auto kill = [&](std::uint32_t reg) { out.may.erase(reg); out.must.erase(reg); };
    if (in.op == mrb::OP_MOVE) {
      kill(in.args[0]);
      if (before.may.count(in.args[1])) out.may.insert(in.args[0]);
      if (before.must.count(in.args[1])) out.must.insert(in.args[0]);
    } else {
      switch (in.op) {
        case mrb::OP_ENTER: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT:
        case mrb::OP_JMPNIL: case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV:
        case mrb::OP_SETCONST: case mrb::OP_SETMCNST: case mrb::OP_SETUPVAR: case mrb::OP_RAISEIF: case mrb::OP_MATCHERR:
          break;
        default:
          if (!in.args.empty()) kill(in.args[0]);
      }
    }
    auto merge = [&](std::size_t pc, const BlockRegisters &incoming) {
      if (index.count(pc) == 0) return;
      auto it = flow.find(pc);
      if (it == flow.end()) {
        flow[pc] = incoming;
        work.push_back(pc);
        return;
      }
      BlockRegisters joined = it->second;
      joined.may.insert(incoming.may.begin(), incoming.may.end());
      for (auto r = joined.must.begin(); r != joined.must.end();) {
        if (incoming.must.count(*r) == 0) r = joined.must.erase(r);
        else ++r;
      }
      if (joined.may != it->second.may || joined.must != it->second.must) {
        it->second = std::move(joined);
        work.push_back(pc);
      }
    };
    for (const auto &handler : body.catches) {
      if (handler.begin <= in.pc && in.pc < handler.end) merge(handler.target, before);
    }
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
      merge(jump_target(in, s16(in.args[0])), out);
    } else if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) {
      merge(jump_target(in, s16(in.args[1])), out);
      merge(in.pc + in.len, out);
    } else if (in.op == mrb::OP_ENTER && p.opt > 0) {
      for (long j = 0; j <= p.opt && static_cast<std::size_t>(j + 1) < insns.size(); ++j) merge(insns[j + 1].pc, out);
    } else if (in.op != mrb::OP_RETURN && in.op != mrb::OP_RETURN_BLK && in.op != mrb::OP_RETSELF &&
               in.op != mrb::OP_RETNIL && in.op != mrb::OP_RETTRUE && in.op != mrb::OP_RETFALSE &&
               in.op != mrb::OP_BREAK && in.op != mrb::OP_STOP) {
      merge(in.pc + in.len, out);
    }
  }
  return flow;
}

const BlockRegisters &block_registers(const BlockFlow &flow, std::size_t pc) {
  static const BlockRegisters empty;
  const auto it = flow.find(pc);
  return it == flow.end() ? empty : it->second;
}

// Explicit register reads relevant to a block parameter; implicit argument spans are checked separately.
bool register_operand(const mrb::Insn &in, std::size_t i) {
  switch (in.op) {
    case mrb::OP_MOVE: return i == 1;
    case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADINEG:
    case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
    case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADSYM:
    case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
    case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_GETGV: case mrb::OP_GETSV: case mrb::OP_GETIV:
    case mrb::OP_GETCV: case mrb::OP_GETCONST: case mrb::OP_GETUPVAR: case mrb::OP_BLOCK: case mrb::OP_METHOD:
    case mrb::OP_LAMBDA: case mrb::OP_OCLASS: case mrb::OP_TCLASS: case mrb::OP_EXCEPT: case mrb::OP_BLKPUSH:
    case mrb::OP_KEY_P: case mrb::OP_KARG: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB:
    case mrb::OP_SUPER:
      return false;
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
    case mrb::OP_GETMCNST: case mrb::OP_SETMCNST: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ARGARY:
    case mrb::OP_CLASS: case mrb::OP_MODULE: case mrb::OP_EXEC: case mrb::OP_ALIAS: case mrb::OP_UNDEF:
    case mrb::OP_ARRAY: case mrb::OP_ARYPUSH: case mrb::OP_HASH: case mrb::OP_HASHADD: case mrb::OP_SYMBOL:
      return i == 0;
    case mrb::OP_SETUPVAR: case mrb::OP_APOST: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
    case mrb::OP_SEND0: case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_BLKCALL:
    case mrb::OP_DEF: case mrb::OP_TDEF: case mrb::OP_SDEF:
      return i == 0;
    case mrb::OP_AREF: return i == 1;
    case mrb::OP_ARRAY2: case mrb::OP_ASET: return i != 2;
    default:
      return true;
  }
}

// call_ok: the body is a method, whose block register is set from the method's block at entry (the block value, a Proc to
// the program, or nil when the call gave none), so any read of it is lowered: the value is kept (an instance variable, a
// local, a return), tested (nil?), called (`b.call(args)` on a register that holds it is a yield of the block, lower_irep's
// SEND case; on any other register the value's call, mrbbc_call_any) or passed on (h(&b)). The block outlives the call:
// its closure and the frames it reads are heap objects (makes_frame_closure). A block's block parameter is set up in its
// register too (mrbbc_blk_param: the block the yield was handed, `pr.call(args) { }`, else nil), and read as any value there.
unsigned block_reg(unsigned a, unsigned n, unsigned k);  // the block register of a call (below)
bool literal_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                  std::string &name);  // (below)
bool block_param_unread(const mrb::Irep &body, const Params &p, bool call_ok) {
  if (!p.blk || call_ok) return true;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  const BlockFlow flow = block_flow(body, p);
  for (const mrb::Insn &in : insns) {
    const auto &state = block_registers(flow, in.pc);
    const auto &holds = state.may;
    if (in.op == mrb::OP_ENTER && in.pc == 0) continue;
    if (in.op == mrb::OP_MOVE && holds.count(in.args.at(1)) != 0) {
      if (state.must.count(in.args.at(1)) == 0) return false;
      continue;
    }
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) continue;  // the operand is an offset
    // the operands are registers, except the offset of a conditional jump after its register
    const std::size_t nops = (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) ? 1 : in.args.size();
    for (std::size_t i = 0; i < nops; ++i) {
      if (register_operand(in, i) && holds.count(in.args[i]) != 0) return false;
    }
    std::uint32_t a = in.args.empty() ? 0 : in.args[0], span = 0;
    bool is_call = true;
    switch (in.op) {
      case mrb::OP_SEND0:
      case mrb::OP_SSEND0: span = 0; break;
      case mrb::OP_SEND:
      case mrb::OP_SENDB:
      case mrb::OP_SSEND:
      case mrb::OP_SSENDB: span = block_reg(a, in.args.at(2) & 0x0fu, in.args.at(2) >> 4) - a - 1; break;
      case mrb::OP_SUPER: span = block_reg(a, in.args.at(1) & 0x0fu, in.args.at(1) >> 4) - a - 1; break;
      case mrb::OP_BLKCALL: span = in.args.at(1); break;
      default: is_call = false; break;
    }
    if (!is_call) continue;
    const bool reads_block = in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SUPER;
    const bool self_call = in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SUPER;
    for (std::uint32_t r : holds) {
      if (a + (self_call ? 1 : 0) <= r && r <= a + span + (reads_block ? 1 : 0) && holds.count(r) != 0) return false;
    }
  }
  return true;
}

// Whether a body has only required parameters, the case vm.c's ENTER takes on its fast path: there an empty `**h` splat is
// passed as a positional hash (vm.c counts the keyword hash with the arguments; see mrbbc_bind and check_arity). A `&nil`
// parameter is not on that path (its bit is outside the fast path's mask).
bool fast_params(const Params &p) { return p.opt == 0 && p.rest == 0 && p.post == 0 && p.kd == 0 && !p.noblock; }

// The parameters of a body the lowering has checked (see body_params).
Params params_of(const mrb::Irep &body) {
  Params p;
  if (!body_params(body, p)) throw std::runtime_error("malformed: a function body with parameters that are not lowered");
  return p;
}

// The pool and symbol operands, checked against the irep.
const mrb::Pool &pool_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc) {
  if (i >= irep.pool.size()) {
    throw std::runtime_error("malformed: pool entry " + std::to_string(i) + " at pc " + std::to_string(pc) + " of " +
                             std::to_string(irep.pool.size()));
  }
  return irep.pool[i];
}

const std::string &sym_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc) {
  if (i >= irep.syms.size()) {
    throw std::runtime_error("malformed: symbol " + std::to_string(i) + " at pc " + std::to_string(pc) + " of " +
                             std::to_string(irep.syms.size()));
  }
  return irep.syms[i];
}

// The child irep an operand names (a TDEF's body or a BLOCK's), checked against the irep.
// Whether an instruction of body, or of any block nested in it, satisfies pred (the children of a body are its reps).
bool subtree_has(const mrb::Irep &body, bool (*pred)(const mrb::Insn &)) {
  for (const mrb::Insn &in : mrb::decode_iseq(body)) {
    if (pred(in)) return true;
  }
  for (const mrb::Irep &child : body.reps) {
    if (subtree_has(child, pred)) return true;
  }
  return false;
}

const mrb::Irep &child_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc) {
  if (i >= irep.reps.size()) {
    throw std::runtime_error("malformed: child " + std::to_string(i) + " at pc " + std::to_string(pc) + " of " +
                             std::to_string(irep.reps.size()));
  }
  return irep.reps[i];
}

bool ext_prefix(const mrb::Insn &in) { return in.op == mrb::OP_EXT1 || in.op == mrb::OP_EXT2 || in.op == mrb::OP_EXT3; }

// The index of the instruction before insns[i] and its EXT prefix (insns.size() when there is none).
std::size_t before(const std::vector<mrb::Insn> &insns, std::size_t i) {
  if (i > 0 && ext_prefix(insns[i - 1])) --i;
  return i == 0 ? insns.size() : i - 1;
}

// The DEF that a METHOD at insns[i] feeds, or nullptr. mruby's codegen writes a def whose body is child 256 or later as
// TCLASS a; METHOD a+1 c; DEF a sym (TDEF holds one byte for c), which is a TDEF a sym c in two steps; the lowering takes
// the pair and nothing else METHOD makes. A `def obj.name` past child 255 is SCLASS a; METHOD a+1 c; DEF a sym with obj in
// R[a]: an SDEF a sym c in steps (wide_sdef), which defines the method on obj's singleton class.
const mrb::Insn *wide_def(const std::vector<mrb::Insn> &insns, std::size_t i) {
  if (insns[i].op != mrb::OP_METHOD) return nullptr;
  const std::size_t t = before(insns, i);  // the TCLASS or SCLASS
  if (t == insns.size() || (insns[t].op != mrb::OP_TCLASS && insns[t].op != mrb::OP_SCLASS) ||
      insns[t].args[0] + 1 != insns[i].args[0])
    return nullptr;
  std::size_t j = i + 1;
  if (j < insns.size() && ext_prefix(insns[j])) ++j;
  if (j >= insns.size() || insns[j].op != mrb::OP_DEF || insns[j].args[0] + 1 != insns[i].args[0]) return nullptr;
  return &insns[j];
}

// Whether the wide def whose METHOD is insns[i] (wide_def) is a singleton one: its METHOD follows an SCLASS, not a TCLASS.
bool wide_sdef(const std::vector<mrb::Insn> &insns, std::size_t i) {
  return wide_def(insns, i) != nullptr && insns[before(insns, i)].op == mrb::OP_SCLASS;
}

// The member names of a Struct.new(:a, :b) call at insns[i] (SEND R[a] :new n): R[a] is the constant Struct, loaded just before
// the symbols, and each argument R[a+1..a+n] is a Symbol literal loaded right before the call, in order. Empty otherwise.
std::vector<std::string> struct_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if ((in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB) || sym_at(irep, in.args[1], in.pc) != "new") return {};
  const unsigned n = in.args[2] & 0x0f;
  if ((in.args[2] >> 4) != 0 || n == 0 || n == 15) return {};
  std::vector<std::string> names(n);
  std::size_t j = i;
  // with a literal block (SENDB): the BLOCK into the block register is right before the call
  if (in.op == mrb::OP_SENDB) {
    if (j == 0 || insns[j - 1].op != mrb::OP_BLOCK || insns[j - 1].args[0] != in.args[0] + n + 1) return {};
    --j;
  }
  for (unsigned k = n; k > 0; --k) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;  // a LOADSYM(EXT2) of a symbol past 255, or the call's own prefix
    if (j == 0) return {};
    const mrb::Insn &ld = insns[--j];
    if ((ld.op != mrb::OP_LOADSYM && ld.op != mrb::OP_SYMBOL) || ld.args[0] != in.args[0] + k) return {};
    if (ld.op == mrb::OP_SYMBOL) {
      const mrb::Pool &pool = pool_at(irep, ld.args[1], ld.pc);
      if (pool.kind != mrb::Pool::Kind::Str) return {};
      names[k - 1] = pool.s;
    } else {
      names[k - 1] = sym_at(irep, ld.args[1], ld.pc);
    }
    if (!plain_symbol(names[k - 1])) return {};
  }
  if (j > 0 && ext_prefix(insns[j - 1])) --j;
  if (j == 0) return {};
  const mrb::Insn &recv = insns[--j];
  if (recv.op != mrb::OP_GETCONST || recv.args[0] != in.args[0] || sym_at(irep, recv.args[1], recv.pc) != "Struct") return {};
  return names;
}

bool is_jump_op(int op);

// The calls on a singleton class that the lowering takes (singleton_alias_site's kind): alias_method(new, old),
// remove_method(names) whose value is not read, class_eval or module_eval of a literal block that does not read its self
// (self_free_block) and define_method (a self call of the send family with the literal name too).
constexpr int kSclAlias = 0, kSclRemove = 1, kSclEval = 2, kSclDefine = 3, kSclPrepend = 4;

// A literal block whose body only defines methods (TDEF) and loads literals, with no parameter: its self (a singleton class
// in CRuby) is never read, so the block may run with the object as self, the defs going to its singleton (instance_blocks).
bool self_free_block(const mrb::Irep &body) {
  for (const mrb::Insn &p : mrb::decode_iseq(body)) {
    switch (p.op) {
      case mrb::OP_ENTER: if (p.args[0] != 0) return false; break;
      case mrb::OP_TDEF: case mrb::OP_LOADNIL: case mrb::OP_LOADSYM: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
      case mrb::OP_NOP: break;
      case mrb::OP_RETURN: if (p.args[0] == 0) return false; break;
      default: return false;
    }
  }
  return true;
}

// singleton_class (SSEND0, or SEND0 of a receiver) at insns[i] whose value is only the receiver of one call after it (SEND or
// SENDB R[a], no keywords: alias_method of two arguments, remove_method of names whose value the next instruction does not
// read, class_eval or module_eval of a self-free literal block, define_method of a name and a block or a body, or a send of
// the family naming :define_method): the instructions between them set the arguments in the registers above R[a] (none names
// R[a] in any operand, none jumps, and no jump lands among them). The call's index (its kind in *kind: kScl*), or 0.
std::size_t singleton_alias_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, int *kind = nullptr) {
  const mrb::Insn &in = insns[i];
  if ((in.op != mrb::OP_SSEND0 && in.op != mrb::OP_SEND0) || sym_at(irep, in.args[1], in.pc) != "singleton_class") return 0;
  const std::uint32_t a = in.args[0];
  std::size_t j = i + 1;
  int found = -1;
  for (; j < insns.size(); ++j) {
    const mrb::Insn &p = insns[j];
    if ((p.op == mrb::OP_SEND || p.op == mrb::OP_SENDB) && p.args[0] == a) {
      const std::string call = sym_at(irep, p.args[1], p.pc);
      const unsigned n = p.args[2] & 0x0f, k = p.args[2] >> 4;
      std::string lit;
      if (k != 0 || n == 15) return 0;
      if (p.op == mrb::OP_SEND && call == "alias_method" && n == 2) found = kSclAlias;
      else if (p.op == mrb::OP_SEND && call == "remove_method" && n >= 1) found = kSclRemove;
      else if (p.op == mrb::OP_SEND && call == "prepend" && n >= 1) found = kSclPrepend;
      else if (p.op == mrb::OP_SENDB && (call == "class_eval" || call == "module_eval") && n == 0 && insns[j - 1].op == mrb::OP_BLOCK &&
               insns[j - 1].args[0] == a + 1 && self_free_block(child_at(irep, insns[j - 1].args[1], insns[j - 1].pc)))
        found = kSclEval;
      else if (call == "define_method" && ((p.op == mrb::OP_SENDB && n == 1) || (p.op == mrb::OP_SEND && n == 2)))
        found = kSclDefine;
      else if ((call == "send" || call == "__send__" || call == "public_send") && literal_name(irep, insns, j, a + 1, lit) &&
               lit == "define_method" && ((p.op == mrb::OP_SENDB && n == 2) || (p.op == mrb::OP_SEND && n == 3)))
        found = kSclDefine;
      else return 0;
      break;
    }
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN || p.op == mrb::OP_RETURN_BLK || p.op == mrb::OP_BREAK) return 0;
    // an argument's instruction writes a register above R[a] (and reads none at or below it but locals, which its second
    // operand names unless that operand is a symbol, a literal, a child or another frame's register)
    if (p.args.empty() || p.args[0] <= a) return 0;
    const bool b_free = p.op == mrb::OP_LOADSYM || p.op == mrb::OP_LOADL || p.op == mrb::OP_LOADI8 || p.op == mrb::OP_LOADINEG ||
                        p.op == mrb::OP_LOADI16 || p.op == mrb::OP_LOADI32 || p.op == mrb::OP_STRING ||
                        p.op == mrb::OP_SYMBOL || p.op == mrb::OP_GETCONST || p.op == mrb::OP_GETUPVAR || p.op == mrb::OP_GETIV ||
                        p.op == mrb::OP_GETGV || p.op == mrb::OP_BLOCK || p.op == mrb::OP_LAMBDA;
    for (std::size_t k = 1; k < p.args.size() && !b_free; ++k) {
      if (p.args[k] == a) return 0;
    }
  }
  if (j >= insns.size()) return 0;
  if (found == kSclRemove || found == kSclPrepend) {
    // remove_method's (and prepend's) value is the singleton class, which the lowering does not make: the next instruction must not read it
    if (j + 1 >= insns.size()) return 0;
    const mrb::Insn &nx = insns[j + 1];
    const bool dead = (nx.op == mrb::OP_RAISEIF || nx.op == mrb::OP_RETURN) ? nx.args[0] != a
                      : nx.op == mrb::OP_RETNIL || nx.op == mrb::OP_JMP || nx.op == mrb::OP_STOP ? true
                      : !nx.args.empty() && nx.args[0] == a &&
                        (nx.op == mrb::OP_LOADNIL || nx.op == mrb::OP_LOADSELF || nx.op == mrb::OP_LOADSYM ||
                         nx.op == mrb::OP_LOADTRUE || nx.op == mrb::OP_LOADFALSE || nx.op == mrb::OP_LOADI8 ||
                         nx.op == mrb::OP_STRING || nx.op == mrb::OP_GETIV || (nx.op == mrb::OP_MOVE && nx.args[1] != a));
    if (!dead) return 0;
  }
  for (const mrb::Insn &p : insns) {
    if (!is_jump_op(p.op)) continue;
    const std::uint32_t off = (p.op == mrb::OP_JMP || p.op == mrb::OP_JMPUW) ? p.args.at(0) : p.args.at(1);
    const std::size_t t = jump_target(p, s16(off));
    if (t > in.pc && t <= insns[j].pc) return 0;
  }
  if (kind != nullptr) *kind = found;
  return j;
}

// The block of a Class.new { ... } or Class.new(superclass) { ... } call at insns[i] (SENDB R[a] :new, no keywords, the BLOCK
// right before it; R[a] is the constant Class, the last instruction before it that names R[a] first), or of a Struct.new of
// literal members with a literal block (struct_names); nullptr otherwise. The runtime checks the receiver too.
const mrb::Irep *class_exec_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SENDB || sym_at(irep, in.args[1], in.pc) != "new" || (in.args[2] >> 4) != 0) return nullptr;
  const unsigned n = in.args[2] & 0x0f;
  if (i == 0 || insns[i - 1].op != mrb::OP_BLOCK || insns[i - 1].args[0] != in.args[0] + n + 1) return nullptr;
  const mrb::Irep *blk = &child_at(irep, insns[i - 1].args[1], insns[i - 1].pc);
  if (!struct_names(irep, insns, i).empty()) return blk;
  if (n > 1) return nullptr;
  for (std::size_t j = i - 1; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN) return nullptr;
    if (p.args.empty() || p.args[0] != in.args[0]) continue;
    if (p.op == mrb::OP_GETCONST && sym_at(irep, p.args[1], p.pc) == "Class") return blk;
    if (p.op == mrb::OP_GETCONST && sym_at(irep, p.args[1], p.pc) == "Module" && n == 0) return blk;
    return nullptr;
  }
  return nullptr;
}

// The member names of a Data.define(:a, :b) call at insns[i] (SEND or SENDB R[a] :define n, no keywords; a SENDB has its
// literal block right before it): R[a] is the constant Data, loaded just before the symbols, and each argument is a Symbol
// literal loaded right before the call, in order (none for Data.define with no members). False otherwise.
bool data_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::vector<std::string> &names) {
  const mrb::Insn &in = insns[i];
  if ((in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB && in.op != mrb::OP_SEND0) ||
      sym_at(irep, in.args[1], in.pc) != "define")
    return false;
  const unsigned n = in.op == mrb::OP_SEND0 ? 0 : in.args[2] & 0x0f;
  if ((in.op != mrb::OP_SEND0 && (in.args[2] >> 4) != 0) || n == 15) return false;
  names.assign(n, std::string());
  std::size_t j = i;
  if (in.op == mrb::OP_SENDB) {
    if (j == 0 || insns[j - 1].op != mrb::OP_BLOCK || insns[j - 1].args[0] != in.args[0] + n + 1) return false;
    --j;
  }
  for (unsigned k = n; k > 0; --k) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;  // as in struct_names
    if (j == 0) return false;
    const mrb::Insn &ld = insns[--j];
    if ((ld.op != mrb::OP_LOADSYM && ld.op != mrb::OP_SYMBOL) || ld.args[0] != in.args[0] + k) return false;
    if (ld.op == mrb::OP_SYMBOL) {
      const mrb::Pool &pool = pool_at(irep, ld.args[1], ld.pc);
      if (pool.kind != mrb::Pool::Kind::Str) return false;
      names[k - 1] = pool.s;
    } else {
      names[k - 1] = sym_at(irep, ld.args[1], ld.pc);
    }
    if (!plain_symbol(names[k - 1]) || names[k - 1].back() == '?' || names[k - 1].back() == '!') return false;
    for (unsigned m = k; m < n; ++m) {
      if (names[m] == names[k - 1]) return false;
    }
  }
  if (j > 0 && ext_prefix(insns[j - 1])) --j;
  if (j == 0) return false;
  const mrb::Insn &recv = insns[--j];
  return recv.op == mrb::OP_GETCONST && recv.args[0] == in.args[0] && sym_at(irep, recv.args[1], recv.pc) == "Data";
}

// Whether insns[i] sends union, escape or quote to the constant Regexp: a SEND whose receiver register was last set by
// GETCONST Regexp, with no jump or return between and none landing between them.
bool regexp_class_send(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "union" && name != "escape" && name != "quote") return false;
  for (std::size_t j = i; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN) return false;
    if (p.args.empty() || p.args[0] != in.args[0]) continue;
    if (p.op != mrb::OP_GETCONST || sym_at(irep, p.args[1], p.pc) != "Regexp") return false;
    for (const mrb::Insn &q : insns) {
      if (!is_jump_op(q.op)) continue;
      const std::uint32_t off = (q.op == mrb::OP_JMP || q.op == mrb::OP_JMPUW) ? q.args.at(0) : q.args.at(1);
      const std::size_t t = jump_target(q, s16(off));
      if (t > p.pc && t <= in.pc) return false;
    }
    return true;
  }
  return false;
}

// A class_eval, module_eval, class_exec or module_exec call at insns[i] with a literal block (SENDB R[a] or SSENDB R[a], no
// keywords and no splat; class_eval and module_eval of no argument): its kind (kEval*), its block, and its receiver: "" for
// self (an SSENDB, or a LOADSELF into R[a]), the name of a constant (GETCONST R[a], or GETMCNST R[a] of its last name), or "?"
// for another receiver. -1 for any other instruction.
int eval_block_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, const mrb::Irep *&blk,
                    std::string &recv) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) return -1;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  int kind = name == "class_eval" || name == "module_eval" ? kEvalClass
             : name == "class_exec" || name == "module_exec" ? kEvalClassExec : -1;
  if (kind < 0) return -1;
  const unsigned n = in.args[2] & 0x0f;
  if ((in.args[2] >> 4) != 0 || n == 15) return -1;
  if (kind == kEvalClass && n != 0) return -1;
  if (i == 0 || insns[i - 1].op != mrb::OP_BLOCK || insns[i - 1].args[0] != in.args[0] + n + 1) return -1;
  blk = &child_at(irep, insns[i - 1].args[1], insns[i - 1].pc);
  recv = "?";
  if (in.op == mrb::OP_SSENDB) {
    recv.clear();
    return kind;
  }
  std::size_t at = i;
  for (std::size_t j = i - 1; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN) break;
    if (p.args.empty() || p.args[0] != in.args[0]) continue;
    if (p.op == mrb::OP_LOADSELF) recv.clear();
    else if (p.op == mrb::OP_GETCONST || p.op == mrb::OP_GETMCNST) recv = sym_at(irep, p.args[1], p.pc);
    at = j;
    break;
  }
  // a jump that lands between the receiver's instruction and the call leaves the receiver unknown
  if (recv != "?" && at < i) {
    for (const mrb::Insn &p : insns) {
      if (!is_jump_op(p.op)) continue;
      const std::uint32_t off = (p.op == mrb::OP_JMP || p.op == mrb::OP_JMPUW) ? p.args.at(0) : p.args.at(1);
      const std::size_t t = jump_target(p, s16(off));
      if (t > insns[at].pc && t <= in.pc) recv = "?";
    }
  }
  return kind;
}

// A self call to_enum(:m, args) or enum_for at insns[i] (SSEND or SSEND0 R[a], no keywords, no splat) whose value is only the
// receiver of an each with a block (SENDB R[a] :each 0 right after it, the instructions between them setting registers past
// R[a], no jump into them): the index of the each; 0 otherwise.
std::size_t enum_each_site(const std::vector<mrb::Insn> &insns, const mrb::Irep &irep, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0) return 0;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "to_enum" && name != "enum_for") return 0;
  if (in.op == mrb::OP_SSEND && ((in.args[2] >> 4) != 0 || (in.args[2] & 0x0f) == 15)) return 0;
  const unsigned a = in.args[0];
  for (std::size_t j = i + 1; j < insns.size() && j <= i + 3; ++j) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN || p.op == mrb::OP_RETURN_BLK || p.op == mrb::OP_BREAK) return 0;
    if (p.op == mrb::OP_SENDB && p.args[0] == a && sym_at(irep, p.args[1], p.pc) == "each" && p.args[2] == 0) {
      for (const mrb::Insn &q : insns) {
        if (!is_jump_op(q.op)) continue;
        const std::uint32_t off = (q.op == mrb::OP_JMP || q.op == mrb::OP_JMPUW) ? q.args.at(0) : q.args.at(1);
        const std::size_t t = jump_target(q, s16(off));
        if (t > in.pc && t <= p.pc) return 0;
      }
      return j;
    }
    if (p.op != mrb::OP_BLOCK && p.op != mrb::OP_MOVE && p.op != mrb::OP_GETUPVAR && p.op != mrb::OP_LOADNIL) return 0;
    if (p.args.empty() || p.args[0] <= a) return 0;
  }
  return 0;
}

// The names of a class body's attr_reader, attr_writer or attr_accessor call at insns[i] (SSEND R[a] n): each argument
// R[a+1..a+n] is set by the LOADSYM right before the call, in order, as mrbc compiles `attr_reader :x, :y`. An argument
// may also be a local that the LOADSYM right before a MOVE set (`n = :x; attr_reader n`). Empty for any other instruction,
// and for a call whose arguments are not those symbols (it is refused, as before). first, when given, gets the index of the
// call's first argument-setting instruction: the call's instructions are insns[first..i], all of them.
std::vector<std::string> attr_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                                    std::size_t *first = nullptr) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND) return {};
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "attr_reader" && name != "attr_writer" && name != "attr_accessor") return {};
  unsigned n = in.args[2] & 0x0f;
  if ((in.args[2] >> 4) != 0 || n == 0) return {};
  std::size_t j = i;
  // past 14 arguments mrbc packs them into one array, R[a+1] = ARRAY R[a+1] count, after the symbols it collects
  if (n == 15) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j == 0) return {};
    const mrb::Insn &ary = insns[--j];
    if (ary.op != mrb::OP_ARRAY || ary.args[0] != in.args[0] + 1 || ary.args[1] == 0) return {};
    n = ary.args[1];
  }
  std::vector<std::string> names(n);
  for (unsigned k = n; k > 0; --k) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j == 0) return {};
    const mrb::Insn *ld = &insns[--j];
    if (ld->op == mrb::OP_MOVE && ld->args[0] == in.args[0] + k) {
      if (j == 0) return {};
      const unsigned local = ld->args[1];
      ld = &insns[--j];
      if ((ld->op != mrb::OP_LOADSYM && ld->op != mrb::OP_SYMBOL) || ld->args[0] != local) return {};
    } else if ((ld->op != mrb::OP_LOADSYM && ld->op != mrb::OP_SYMBOL) || ld->args[0] != in.args[0] + k) {
      return {};
    }
    if (ld->op == mrb::OP_SYMBOL) {
      const mrb::Pool &pool = pool_at(irep, ld->args[1], ld->pc);
      if (pool.kind != mrb::Pool::Kind::Str) return {};
      names[k - 1] = pool.s;
    } else {
      names[k - 1] = sym_at(irep, ld->args[1], ld->pc);
    }
    if (!plain_symbol(names[k - 1])) return {};
  }
  if (first != nullptr) *first = j;
  return names;
}

bool alias_method_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::string &fresh,
                        std::string &old);

// A call that a `class << obj` body makes on its self and that is lowered there (lower_send's sclass cases): an attr_reader,
// attr_writer or attr_accessor of literal symbols (attr_names), private, public or protected with no arguments, no block and
// no keywords, or alias_method of two literal names (alias_method_names), when the program defines no method of that name.
// first gets the index of the call's first instruction (the argument-setting instructions of attr_names come before the
// call). The other self calls of such a body are refused (sclass_self_op).
bool sclass_call(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::size_t &first) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (attr_names(irep, insns, i, &first).size() != 0) return true;
  first = i;
  std::string fresh, old;
  if (name == "alias_method" && sh.defined.count(name) == 0 && in.op == mrb::OP_SSEND && in.args[2] == 2 &&
      alias_method_names(irep, insns, i, fresh, old) && (plain_symbol(fresh) || operator_symbol(fresh)) &&
      (plain_symbol(old) || operator_symbol(old)))
    return true;
  const bool bare = in.op == mrb::OP_SSEND0 || in.args[2] == 0;
  return bare && (name == "private" || name == "public" || name == "protected") && sh.defined.count(name) == 0;
}

// Whether an instruction reads or acts on self, which a `class << obj` body (and a block it makes) has as the object, not as
// its singleton class: a self call, self itself, an instance or class variable (the singleton class's), a def target or a
// class opened in it, super. Those are refused there, except the calls sclass_call takes and, in a `class << self` body of a
// class, a constant (mrbbc_setconst_singleton), an alias (mrbbc_alias_singleton) and the defs (singleton methods).
bool sclass_self_op(int op) {
  switch (op) {
    case mrb::OP_LOADSELF: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_GETIV:
    case mrb::OP_SETIV: case mrb::OP_GETCV: case mrb::OP_SETCV: case mrb::OP_TCLASS: case mrb::OP_CLASS:
    case mrb::OP_MODULE: case mrb::OP_SCLASS: case mrb::OP_EXEC: case mrb::OP_DEF: case mrb::OP_METHOD:
    case mrb::OP_UNDEF: case mrb::OP_SUPER: case mrb::OP_ARGARY: case mrb::OP_BLKPUSH: case mrb::OP_SETCONST:
    case mrb::OP_ALIAS:
      return true;
    default:
      return false;
  }
}

// The `class << obj` body a body runs with the self of: the body itself, or for a block the body its chain of blocks starts in
// (a block's self is its creator's). nullptr when that is not a `class << obj` body.
// The define_method body (Shared::dm_bodies) a block is in: itself, or the block its chain of creators passes through; nullptr
// for none.
const mrb::Irep *dm_home(const Shared &sh, const mrb::Irep *b) {
  while (b != nullptr && sh.block_ids.count(b) != 0) {
    if (sh.dm_bodies.count(b) != 0) return b;
    auto it = sh.creator.find(b);
    b = it == sh.creator.end() ? nullptr : it->second;
  }
  return nullptr;
}

// The frame of the define_method body dm (dm_home) as an operand of the block irep, which is dm or a block in it: its own frame
// (R(0)), the frame it was made in (%3), or a frame of its closure's (mrbbc_upframe, see GETUPVAR).
std::string dm_frame(Ctx &c, const Shared &sh, const mrb::Irep &irep, const mrb::Irep *dm) {
  if (&irep == dm) return c.reg(0);
  const int level = sh.depth.at(&irep) - 1 - sh.depth.at(dm);
  if (level == 0) return "%3";
  if (sh.depth.at(&irep) == 2) return "%4";
  const std::string fp = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_upframe\" %5 (const long " + num(level - 1) +
         ")))");
  return fp;
}

const mrb::Irep *sclass_home(const Shared &sh, const mrb::Irep &irep, Kind kind) {
  const mrb::Irep *b = &irep;
  if (kind == Kind::Block) {
    while (sh.block_ids.count(b) != 0) {
      // a define_method body runs with the receiver of the method as self, not the object of the body that made it
      if (sh.dm_bodies.count(b) != 0) return nullptr;
      auto it = sh.creator.find(b);
      if (it == sh.creator.end()) return nullptr;
      b = it->second;
    }
  } else if (kind != Kind::Class) {
    return nullptr;
  }
  return sh.sclass_bodies.count(b) != 0 ? b : nullptr;
}

// An attr_reader, attr_writer or attr_accessor call (SSEND, no keyword arguments) whose names are known only at run time: in a
// class body (not a `class << obj` one) whose arguments are not literal symbols (attr_names), or in a block, whose self is a
// class when it runs in a class body or a class method (mrbbc_attr_dyn raises NoMethodError for any other self). Such a
// call defines run-time accessors (Shared::dyn_reader, dyn_writer).
bool dyn_attr_site(const Shared &sh, const mrb::Irep &irep, Kind kind, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND || (in.args[2] >> 4) != 0) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "attr_reader" && name != "attr_writer" && name != "attr_accessor") return false;
  if (kind == Kind::Block) return true;
  return kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0 && attr_names(irep, insns, i).empty();
}

// alias_method with two literal names (a Symbol or a String on the same lines as the call, as attr_names reads them):
// whether R[a+1] and R[a+2] are those, and the names when they are.
bool is_jump_op(int op);
bool alias_method_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, std::string &fresh,
                        std::string &old) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND || sym_at(irep, in.args[1], in.pc) != "alias_method") return false;
  std::string names[2];
  for (int k = 0; k < 2; k++) {
    unsigned reg = in.args[0] + 1 + static_cast<unsigned>(k);
    std::size_t j = i;
    bool found = false;
    while (j-- > 0) {
      const mrb::Insn &w = insns[j];
      if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
      if (w.args[0] == reg) {
        found = true;
        break;
      }
    }
    if (!found) return false;
    const mrb::Insn &ld = insns[j];
    if (ld.op == mrb::OP_LOADSYM) {
      names[k] = sym_at(irep, ld.args.at(1), ld.pc);
    } else if (ld.op == mrb::OP_SYMBOL) {
      const mrb::Pool &pool = pool_at(irep, ld.args.at(1), ld.pc);
      if (pool.kind != mrb::Pool::Kind::Str) return false;
      names[k] = pool.s;
    } else if (ld.op == mrb::OP_STRING || ld.op == mrb::OP_FSTRING) {
      const mrb::Pool &pool = pool_at(irep, ld.args.at(1), ld.pc);
      if (pool.kind != mrb::Pool::Kind::Str) return false;
      names[k] = pool.s;
    } else {
      return false;
    }
    for (std::size_t t = j + 1; t < i; ++t) {
      const mrb::Insn &m = insns[t];
      if (is_jump_op(m.op)) return false;
      if (ext_prefix(m) || m.args.empty()) continue;
      if (m.args[0] <= reg) return false;
    }
  }
  fresh = names[0];
  old = names[1];
  return true;
}

// Finds the functions of the module: every TDEF's body is a method and every BLOCK's body a block, each numbered in the
// order found (the main program first, then the children in order), and the names the program defines are recorded.
// `kind` is what irep lowers to, and `home_main` says that its home (the function a `return` from it leaves; for a block)
// is the main program.
// `method` is the method body that this irep is made in (for a block: the method its chain of blocks starts in; nullptr
// for the main program and a class body). A block child records it, so that a SUPER in the block finds the method's owner.
// Float items of Arrays (docs/notes/mrbbc-pathb.md): only a function with a SETIDX and a + - * or / stores a Float item
// unboxed (lower_irep's fset_at). In a program with none no item is ever unboxed, and the inline GETIDX neither tests for one
// nor gives its double to a Float operator (which would cost an Integer operand a flag test).
void fitem_scan(Shared &sh, const std::vector<mrb::Insn> &insns) {
  bool set = false, arith = false;
  for (const mrb::Insn &in : insns) {
    set = set || in.op == mrb::OP_SETIDX;
    arith = arith || in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV;
  }
  if ((set && arith) || g_module_mode) sh.fitems = true;  // (another module may store one)
}

// Float block results (flt_blk): a map whose block computes with + - * / may push its Floats as unboxed items of its result
// (mrbbc_it_push_flt), which the lowered code's reads must then test for, as fitem_scan's stores
void fitem_map_scan(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  for (std::size_t j = 1; j < insns.size() && !sh.fitems; ++j) {
    const mrb::Insn &in = insns[j], &prev = insns[j - 1];
    if (in.op != mrb::OP_SENDB || prev.op != mrb::OP_BLOCK || in.args.at(1) >= irep.syms.size() ||
        prev.args.at(1) >= irep.reps.size())
      continue;
    const std::string &name = irep.syms[in.args.at(1)];
    if (name != "map" && name != "collect") continue;
    for (const mrb::Insn &b : mrb::decode_iseq(irep.reps[prev.args.at(1)])) {
      if (b.op == mrb::OP_ADD || b.op == mrb::OP_SUB || b.op == mrb::OP_MUL || b.op == mrb::OP_DIV) sh.fitems = true;
    }
  }
}

void collect(Shared &sh, const mrb::Irep &irep, Kind kind, bool home_main, bool home_prog, const mrb::Irep *method) {
  // what each child is: a method body (TDEF), a block body (BLOCK) or a class body (EXEC), and for a block whether its home
  // is not a method (the block is made by the main program, a class body, or a block of one of those)
  const bool child_home_main = kind == Kind::Main || kind == Kind::Class || (kind == Kind::Block && home_main);
  // whether the home of a child block is the main program (not a class body, nor a method)
  const bool child_home_prog = kind == Kind::Main || (kind == Kind::Block && home_prog);
  std::vector<bool> child_prog(irep.reps.size(), false);
  const mrb::Irep *own = kind == Kind::Method ? &irep : method;  // the method the blocks of this irep are made in
  std::vector<std::pair<Kind, bool>> child_kind(irep.reps.size(), std::make_pair(Kind::Method, false));
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  fitem_scan(sh, insns);
  fitem_map_scan(sh, irep, insns);  // (Float block results)
  // singleton: a def obj.name (SDEF), a method of the receiver's singleton class, dispatched like a name of a class body
  // and never a top-level method
  auto add_def = [&](std::uint32_t child, std::uint32_t sym, std::size_t pc, bool singleton) {
    const mrb::Irep *body = &child_at(irep, child, pc);
    if (sh.method_ids.count(body) == 0) {
      sh.method_ids[body] = next_method_id(sh);
      sh.methods.push_back(body);
    }
    const std::string name = sym_at(irep, sym, pc);
    sh.defined.insert(name);
    sh.method_names[body] = name;
    if (singleton || kind == Kind::Class || kind == Kind::Block) sh.in_class.insert(name);
    if (!singleton && kind == Kind::Main) {
      sh.top.insert(name);
      sh.top_methods[name].push_back(body);
    }
    child_kind[child] = std::make_pair(Kind::Method, false);
  };
  // the class or module name each register was given by a CLASS or MODULE in this body, for the EXEC that runs its body
  std::map<std::uint32_t, std::string> pending_cls;
  std::map<std::uint32_t, std::string> child_name;  // child index -> the class name its body runs under
  std::map<std::uint32_t, bool> pending_hash_sub;    // the register of a CLASS whose superclass is Hash
  std::set<std::uint32_t> sclass_child;              // the children that are `class << self` bodies (sclass_self)
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_RETURN_BLK && kind == Kind::Block && home_prog) sh.top_return = true;
    if (in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB) {
      const std::string call = sym_at(irep, in.args[1], in.pc);
      if (call == "lambda" || call == "define_method" || call == "define_singleton_method") {
        const std::size_t prev = before(insns, i);
        const unsigned breg = block_reg(in.args[0], in.args[2] & 0x0fu, in.args[2] >> 4);
        if (prev < insns.size() && insns[prev].op == mrb::OP_BLOCK && insns[prev].args[0] == breg)
          sh.literal_block_of[&child_at(irep, insns[prev].args[1], insns[prev].pc)] = call;
      }
    }
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) {
      pending_cls[in.args[0]] = sym_at(irep, in.args[1], in.pc);
      // `class X < Hash`: the superclass R[a+1] is GETCONST Hash, just before the CLASS
      const std::size_t sup = before(insns, i);
      pending_hash_sub[in.args[0]] = in.op == mrb::OP_CLASS && sup < insns.size() && insns[sup].op == mrb::OP_GETCONST &&
                                     insns[sup].args[0] == in.args[0] + 1 && sym_at(irep, insns[sup].args[1], insns[sup].pc) == "Hash";
      // `class A::B` (or `class A::B::C`) at the top level: the base R[a] is a constant chain (GETCONST A, GETMCNST B), after
      // which only the superclass R[a+1] is loaded. The body's cref is the one class A::B, not A then B: the scope is written
      // "A|B" (`|` joins the names of one cref; the runtime reads it as `::` and never walks out to A).
      if (sh.lexical.count(&irep) == 0 || sh.lexical.at(&irep).empty()) {
        std::string base;
        std::size_t j = before(insns, i);
        while (j < insns.size() && (insns[j].op == mrb::OP_LOADNIL || insns[j].op == mrb::OP_GETCONST ||
                                     insns[j].op == mrb::OP_GETMCNST) && insns[j].args[0] == in.args[0] + 1 && in.op == mrb::OP_CLASS)
          j = before(insns, j);
        std::vector<std::string> chain;
        while (j < insns.size() && insns[j].op == mrb::OP_GETMCNST && insns[j].args[0] == in.args[0]) {
          chain.push_back(sym_at(irep, insns[j].args[1], insns[j].pc));
          j = before(insns, j);
        }
        if (j < insns.size() && insns[j].op == mrb::OP_GETCONST && insns[j].args[0] == in.args[0]) {
          base = sym_at(irep, insns[j].args[1], insns[j].pc);
          for (auto it = chain.rbegin(); it != chain.rend(); ++it) base += "|" + *it;
          pending_cls[in.args[0]] = base + "|" + pending_cls[in.args[0]];
        }
      }
    }
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) sh.const_names.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETMCNST) sh.const_names.insert(sym_at(irep, in.args[1], in.pc));
    if ((in.op == mrb::OP_GETCONST || in.op == mrb::OP_SSEND) && sym_at(irep, in.args[1], in.pc) == "URI") sh.uses_uri = true;
    if (in.op == mrb::OP_ALIAS && (kind == Kind::Main || kind == Kind::Class)) {
      const std::string name = sym_at(irep, in.args[0], in.pc);
      sh.aliases.emplace_back(name, sym_at(irep, in.args[1], in.pc));
      sh.defined.insert(name);
      if (kind == Kind::Main) sh.top.insert(name);
      else sh.in_class.insert(name);
    }
    // alias_method with two literal names is the same declaration as ALIAS with static names: later calls of the new
    // name dispatch to the source's bodies, while the runtime copies the definition visible when it executes
    // (in a method or a block too: alias_method acts on self's class there)
    if (in.op == mrb::OP_SSEND &&
        (in.args[2] & 0x0f) == 2 && ((in.args[2] >> 4) & 0x0f) == 0 && sym_at(irep, in.args[1], in.pc) == "alias_method") {
      std::string fresh, old;
      if (alias_method_names(irep, insns, i, fresh, old)) {
        sh.aliases.emplace_back(fresh, old);
        sh.defined.insert(fresh);
        if (kind == Kind::Main) sh.top.insert(fresh);
        else sh.in_class.insert(fresh);
      } else {
        sh.dyn_names = true;  // a name known only at run time: send looks a literal name up (lower_send_family)
      }
    }
    if (kind == Kind::Class && in.op == mrb::OP_SSEND) {
      const std::string call = sym_at(irep, in.args[1], in.pc);
      auto &site = sh.attr_sites[{&irep, in.pc}];
      for (const std::string &attr : attr_names(irep, insns, i)) {
        for (bool writer : {false, true}) {
          if (writer ? call == "attr_reader" : call == "attr_writer") continue;
          const std::string mname = writer ? attr + "=" : attr;
          const int id = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[id] = {"@" + attr, writer};
          site.emplace_back(mname, id, writer);
          sh.defined.insert(mname);
          sh.in_class.insert(mname);
        }
      }
      if (site.empty()) sh.attr_sites.erase({&irep, in.pc});
    }
    // an attr_* whose names are known only at run time (dyn_attr_site): the run-time reader and writer bodies it needs
    if (dyn_attr_site(sh, irep, kind, insns, i)) {
      const std::string call = sym_at(irep, in.args[1], in.pc);
      if (call != "attr_writer" && sh.dyn_reader < 0) {
        sh.dyn_reader = next_method_id(sh);
        sh.methods.push_back(nullptr);
      }
      if (call != "attr_reader" && sh.dyn_writer < 0) {
        sh.dyn_writer = next_method_id(sh);
        sh.methods.push_back(nullptr);
      }
    }
    // Struct.new of literal member names: each member is a reader and a writer, accessors of method numbers fixed here
    // (the call defines them, see lower_send)
    int scl = -1;
    if (const std::size_t j = singleton_alias_site(irep, insns, i, &scl)) {
      sh.singleton_class_sites.insert({&irep, in.pc});
      if (scl == kSclAlias) {
        sh.singleton_alias_sites.insert({&irep, insns[j].pc});
        sh.singleton_alias_dyn = sh.dyn_names = true;
      } else {
        sh.singleton_calls[{&irep, insns[j].pc}] = scl;
        if (scl == kSclEval)
          sh.instance_blocks[&child_at(irep, insns[j - 1].args[1], insns[j - 1].pc)] = sym_at(irep, insns[j].args[1], insns[j].pc);
      }
    }
    if ((in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB) && i > 0 && insns[i - 1].op == mrb::OP_BLOCK) {
      const std::string &call = sym_at(irep, in.args[1], in.pc);
      if ((call == "instance_eval" || call == "instance_exec") && (in.args[2] >> 4) == 0 &&
          insns[i - 1].args[0] == block_reg(in.args[0], in.args[2] & 0x0f, 0))
        sh.instance_blocks[&child_at(irep, insns[i - 1].args[1], insns[i - 1].pc)] = call;
    }
    if (regexp_class_send(irep, insns, i)) sh.regexp_class_sites.insert({&irep, in.pc});
    if (const mrb::Irep *cb = class_exec_site(irep, insns, i)) {
      sh.class_exec_sites.insert({&irep, in.pc});
      sh.class_blocks.insert(cb);
    }
    // Data.define of literal members: each member is a reader (an accessor of its own number, which reads the member by
    // its plain name: a Data instance has no instance variables) and its literal block a class block
    std::vector<std::string> data_members;
    if (data_names(irep, insns, i, data_members)) {
      auto &site = sh.data_sites[{&irep, in.pc}];
      for (const std::string &m : data_members) {
        const int get = next_method_id(sh);
        sh.methods.push_back(nullptr);
        sh.accessors[get] = {m, false};
        site.emplace_back(m, get);
        sh.defined.insert(m);
        sh.in_class.insert(m);
      }
      if (in.op == mrb::OP_SENDB) sh.class_blocks.insert(&child_at(irep, insns[i - 1].args[1], insns[i - 1].pc));
    }
    // class_eval and the others with a literal block: kept (collect_define_methods) when the receiver is known
    {
      const mrb::Irep *eb = nullptr;
      std::string erecv;
      const int ek = eval_block_site(irep, insns, i, eb, erecv);
      // self is a class or module in a class body (not a `class << obj` one) and in a class block
      const bool class_self = (kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) ||
                              (kind == Kind::Block && sh.class_blocks.count(&irep) != 0);
      if (ek >= 0 && (erecv.empty() ? class_self : erecv != "?")) {
        sh.eval_candidates.emplace_back(&irep, in.pc, eb, ek, erecv.empty() ? "" : "::" + erecv, sym_at(irep, in.args[1], in.pc));
      }
    }
    // the program's classes and modules: CLASS, MODULE, and a constant set to what a Class.new, Module.new, Struct.new or
    // Data.define site makes (the call right before the SETCONST)
    if (in.op == mrb::OP_CLASS || in.op == mrb::OP_MODULE) sh.type_names.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op == mrb::OP_SETCONST && i > 0 && insns[i - 1].args.size() > 0 && insns[i - 1].args[0] == in.args[0] &&
        (sh.class_exec_sites.count({&irep, insns[i - 1].pc}) != 0 || sh.data_sites.count({&irep, insns[i - 1].pc}) != 0 ||
         sh.struct_sites.count({&irep, insns[i - 1].pc}) != 0 ||
         ((insns[i - 1].op == mrb::OP_SEND || insns[i - 1].op == mrb::OP_SEND0) &&
          sym_at(irep, insns[i - 1].args[1], insns[i - 1].pc) == "new" && i > 1 && insns[i - 2].op == mrb::OP_GETCONST &&
          (sym_at(irep, insns[i - 2].args[1], insns[i - 2].pc) == "Class" ||
           sym_at(irep, insns[i - 2].args[1], insns[i - 2].pc) == "Module"))))
      sh.type_names.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
      const std::vector<std::string> members = struct_names(irep, insns, i);
      if (!members.empty()) {
        auto &site = sh.struct_sites[{&irep, in.pc}];
        for (const std::string &m : members) {
          const int get = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[get] = {"@" + m, false};
          const int set = next_method_id(sh);
          sh.methods.push_back(nullptr);
          sh.accessors[set] = {"@" + m, true};
          site.emplace_back(m, get, set);
          sh.defined.insert(m);
          sh.defined.insert(m + "=");
          sh.in_class.insert(m);
          sh.in_class.insert(m + "=");
        }
      }
    }
    // define_method and define_singleton_method (a self call, a receiver's, or a send of the family with the literal name):
    // the program has the define_method body (Shared::dm_id); a literal block (BLOCK just before the call, into its block
    // register) is a candidate method body, and a literal name a candidate name (lower_module keeps them when the program
    // defines no method of the call's name)
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SEND || in.op == mrb::OP_SENDB) {
      const unsigned dn = in.args[2] & 0x0f, dk = in.args[2] >> 4;
      std::string call = sym_at(irep, in.args[1], in.pc), lit;
      unsigned first = in.args[0] + 1, nargs = dn;
      if ((call == "send" || call == "__send__" || call == "public_send") && dn >= 1 && dn != 15 &&
          literal_name(irep, insns, i, first, lit)) {
        call = lit;
        ++first;
        --nargs;
      }
      if ((call == "define_method" || call == "define_singleton_method") && dk == 0 && dn != 15 && nargs >= 1) {
        if (sh.dm_id < 0) {
          sh.dm_id = next_method_id(sh);
          sh.methods.push_back(nullptr);
        }
        const mrb::Irep *body = nullptr;
        if ((in.op == mrb::OP_SSENDB || in.op == mrb::OP_SENDB) && nargs == 1) {
          const std::size_t p = before(insns, i);
          if (p < insns.size() && insns[p].op == mrb::OP_BLOCK && insns[p].args[0] == block_reg(in.args[0], dn, dk))
            body = &child_at(irep, insns[p].args[1], insns[p].pc);
        }
        sh.dm_candidates.emplace_back(&irep, in.pc, body, call);
        std::string mname;
        if (literal_name(irep, insns, i, first, mname)) sh.dm_name_candidates.emplace_back(mname, call);
        else sh.dm_dynamic = sh.dyn_names = true;
      }
    }
    if (in.op == mrb::OP_TDEF) {
      add_def(in.args[2], in.args[1], in.pc, false);
    } else if (in.op == mrb::OP_SDEF) {
      add_def(in.args[2], in.args[1], in.pc, true);
    } else if (const mrb::Insn *def = wide_def(insns, i)) {
      add_def(in.args[1], def->args[1], in.pc, wide_sdef(insns, i));
    } else if (in.op == mrb::OP_BLOCK || in.op == mrb::OP_LAMBDA) {
      const mrb::Irep *body = &child_at(irep, in.args[1], in.pc);
      if (in.op == mrb::OP_LAMBDA) sh.lambda_bodies.insert(body);
      if (sh.block_ids.count(body) == 0) {
        sh.block_ids[body] = next_block_id(sh);
        sh.blocks.push_back(body);
      }
      if (child_home_main) sh.top_blocks.insert(body);
      if (child_home_prog) sh.main_blocks.insert(body);
      child_prog[in.args[1]] = child_home_prog;
      if (own != nullptr) sh.block_method[body] = own;
      if (kind == Kind::Method) sh.method_blocks.insert(body);
      // a block made by a block takes the frame of its creator's home (BLOCK passes %4 on), so its depth and that frame
      // are the creator's: the frame of the body the chain starts in
      sh.depth[body] = kind == Kind::Block ? sh.depth.at(&irep) + 1 : 1;
      sh.creator[body] = &irep;
      sh.frame_owner[body] = kind == Kind::Block ? sh.frame_owner.at(&irep) : &irep;
      child_kind[in.args[1]] = std::make_pair(Kind::Block, child_home_main);
    } else if (in.op == mrb::OP_EXEC) {
      const mrb::Irep *body = &child_at(irep, in.args[1], in.pc);
      if (pending_cls.count(in.args[0]) != 0) child_name[in.args[1]] = pending_cls[in.args[0]];
      if (pending_hash_sub.count(in.args[0]) != 0 && pending_hash_sub[in.args[0]])
        sh.hash_subclass_bodies.insert(&child_at(irep, in.args[1], in.pc));
      if (sh.class_ids.count(body) == 0) {
        sh.class_ids[body] = static_cast<int>(sh.classes.size());
        sh.classes.push_back(body);
      }
      child_kind[in.args[1]] = std::make_pair(Kind::Class, false);
      // `class << obj` is SCLASS R[a] then EXEC R[a] of the body: a body run this way defines singleton methods
      if (i > 0 && insns[i - 1].op == mrb::OP_SCLASS && insns[i - 1].args[0] == in.args[0]) {
        sh.sclass_bodies.insert(body);
        // `class << self` in a class body: LOADSELF R[a]; SCLASS R[a]; EXEC R[a] (sclass_self)
        if (kind == Kind::Class && i > 1 && insns[i - 2].op == mrb::OP_LOADSELF && insns[i - 2].args[0] == in.args[0] &&
            sh.lexical.count(&irep) != 0 && !sh.lexical.at(&irep).empty() && sh.sclass_bodies.count(&irep) == 0) {
          sh.sclass_self.insert(body);
          sclass_child.insert(in.args[1]);
        }
      }
    }
  }
  // the lexical scope of each child: a class body runs under its own name, and a method or block under its creator's scope
  const std::string own_scope = sh.lexical.count(&irep) != 0 ? sh.lexical.at(&irep) : std::string();
  for (std::size_t i = 0; i < irep.reps.size(); ++i) {
    std::string scope = own_scope;
    if (child_name.count(i) != 0) scope = own_scope.empty() ? child_name[i] : own_scope + "::" + child_name[i];
    if (sclass_child.count(static_cast<std::uint32_t>(i)) != 0) scope = own_scope + "::<<";
    sh.lexical[&irep.reps[i]] = scope;
    const Kind ck = child_kind[i].first;
    const mrb::Irep *cm = ck == Kind::Method ? &irep.reps[i] : ck == Kind::Block ? own : nullptr;
    if (ck == Kind::Method && sh.pruned.count(&irep.reps[i]) != 0) continue;  // never runs: its blocks are not lowered
    collect(sh, irep.reps[i], ck, child_kind[i].second, child_prog[i], cm);
  }
}

// The body an upvar of `level` in the block `irep` reads: level 0 is the body that made the block (its creator), level 1 the
// creator's creator, and so on up to the method or the main program that starts the chain.
const mrb::Irep *upvar_body(const Shared &sh, const mrb::Irep &irep, unsigned level) {
  const mrb::Irep *b = &irep;
  for (unsigned i = 0; i <= level; ++i) {
    auto it = sh.creator.find(b);
    if (it == sh.creator.end()) throw std::runtime_error("malformed: an upvar level past the outermost body");
    b = it->second;
  }
  return b;
}

// The guard of a send of name on the receiver register recv when the program's build leaves out a gem that defines it
// (mrb_gems.hpp): NoMethodError for a receiver whose class finds the name only in removed gems and the program defines no
// method of the name for it (mrbbc_gem_guard). Nothing for a name no removed gem defines.
void emit_gem_guard(Ctx &c, const std::string &recv, const std::string &name) {
  if (!c.sh.gems) return;
  const std::string &tokens = c.sh.gems->tokens(name);
  if (tokens.empty()) return;
  c.line("(eval (call void &\"mrbbc_gem_guard\" " + recv + " @\"" + symbol_data(c.sh, name) + "\" @\"" +
         symbol_data(c.sh, " " + tokens + " ") + "\"))");
}

// Jumps to the function's unwind exit when pending (a bool) holds; close_unwind_exit places the exit.
void emit_unwind_exit(Ctx &c, const std::string &pending) {
  c.unwind_exit = true;
  c.line("(if " + pending + " (then (goto \"unwind_exit\")))");
}

// The end of a body whose checks jump to the unwind exit: there a pending return whose home is this frame is taken into %0
// (what each check did in place before), and the function returns. The body itself returns before it.
void close_unwind_exit(Ctx &c) {
  if (!c.unwind_exit) return;
  const char *fn = c.kind == Kind::Main ? "mrbbc_unwind_top_check" : "mrbbc_unwind_check";
  c.line("(return)");
  c.line("(label \"unwind_exit\")");
  c.line("(let " + c.fresh() + " bool (call bool &\"" + std::string(fn) + "\" %0 $\"frame\"))");
  c.line("(return)");
}

// Whether the value of a call's result must be checked for a `return` leaving a block: the calls of a method or a block
// may run a block that returns out of the method, and the check (mrbbc_unwinding) passes the pending return on.
// Every check of a function jumps to one exit that takes the pending exit (root_frame), so a check site passes no arguments.
void emit_unwind_check(Ctx &c) {
  if (c.kind == Kind::Main && !c.sh.top_return) return;
  std::string p = c.fresh();
  c.line("(let " + p + " bool (call bool &\"mrbbc_unwinding\"))");
  emit_unwind_exit(c, p);
}

// argv[i] = R[a+i] for i in 1..n (argv[0] is the caller's).
void emit_args(Ctx &c, const std::string &argv, unsigned a, unsigned n) {
  for (unsigned i = 1; i <= n; ++i) {
    std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(a + i) + ")");
  }
}

// The argument vector of a call with a receiver: argv[0] is the receiver (self of the method), then the arguments.
void emit_arg_vector(Ctx &c, const std::string &argv, const std::string &self, unsigned a, unsigned n) {
  c.line("(copy " + vsize() + " $\"" + argv + "\" " + self + ")");
  emit_args(c, argv, a, n);
}

// The block of a call that has none: a slot of this frame holding nil, named `name`.
std::string nil_block(Ctx &c, const std::string &name) {
  c.add_slot(name, kV());
  store_tag(c, "$\"" + name + "\"", kTagNil);
  return "$\"" + name + "\"";
}

// The keyword flag of a call: 1 when it has keyword arguments (its hash is argv[n+1], see emit_kwargs), else 0. k = 15 is a
// `**h` splat, whose hash is R[kidx]: vm.c passes it as keywords only when it has a key (an empty one is no argument), so the
// flag is computed by the runtime. Call after emit_kwargs.
std::string kw_flag(Ctx &c, unsigned k, unsigned kidx) {
  if (k == 0) return "(const long 0)";
  if (k != 15) return "(const long 1)";
  const std::string f = c.fresh();
  c.line("(let " + f + " long (call long &\"mrbbc_kw_flag\" " + c.reg(kidx) + "))");
  return f;
}

// The keyword flag of a splat call (n = 15): vm.c's ENTER takes a packed call off its fast path, where only a hash with keys
// counts as a positional argument, so an empty `**h` (as `...` passes it) is no keyword argument at all (mrbbc_kw_flag_splat).
std::string kw_flag_splat(Ctx &c, unsigned k, unsigned kidx) {
  if (k != 15) return kw_flag(c, k, kidx);
  const std::string f = c.fresh();
  c.line("(let " + f + " long (call long &\"mrbbc_kw_flag_splat\" " + c.reg(kidx) + "))");
  return f;
}

// The size of a call's argument vector: self and the n arguments, and the keyword hash after them when the call has keyword
// arguments (k pairs, at R[a+n+1]).
std::size_t argv_slots(unsigned n, unsigned k) { return static_cast<std::size_t>(n) + 1 + (k != 0 ? 1 : 0); }

// The keyword arguments of a call with k pairs at R[kidx] (kidx = a+n+1): a hash of the pairs (in order, as mruby's HASH
// makes it), built in a slot of its own and copied to argv[n+1], where the callee finds it. The registers are the call's,
// and they are left as they are. k = 15: R[kidx] is already the hash (a `**h` splat, built by HASH and HASHCAT as vm.c's
// codegen does, so the callee may take its keys out of it), and it is copied as it is.
void emit_kwargs(Ctx &c, const std::string &argv, unsigned n, unsigned kidx, unsigned k) {
  if (k == 15) {
    std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * (static_cast<long long>(n) + 1)) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(kidx) + ")");
    return;
  }
  const std::string h = "kwhash" + std::to_string(c.pc);
  c.add_slot(h, kV());
  c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
  for (unsigned i = 0; i < k; ++i) {
    c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(kidx + 2 * i) + " " + c.reg(kidx + 2 * i + 1) + "))");
  }
  std::string p = c.fresh();
  c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * (static_cast<long long>(n) + 1)) + "))");
  c.line("(copy " + vsize() + " " + p + " $\"" + h + "\")");
}

// One branch per method of the module named `name`: when id is N, the function of method N runs with (ret, argv, blk, argc,
// kw). The runtime's lookups of a name (mrbbc_find and the others) give only numbers that a def of that name registered
// (mrbbc_def, mrbbc_def_in), so the other methods need no branch; a call site costs the defs of its name, not every method.
// The operands are IR operands: argv is the argument vector (a slot, or a pointer the runtime made for a splat), argc the
// count of positional arguments (the callee's optional parameters depend on it), and kw is 1 when the call gave keyword
// arguments (its hash is argv[argc+1]).
// The body of an accessor's branch (Shared::accessors), inlined at the call site, as miura1729/mruby's JIT inlines a method
// of three instructions whose second is GETIV or SETIV ("アクセサのインライン化"): the instance variable of the receiver
// (argv[0]) through an inline-cache cell of this site (emit_getiv, mrbbc_setiv_ic) instead of a call of the accessor's
// function, whose shared mrbbc_getiv has no cell. The lookup chose the accessor and checked the count, as before; the
// accessor's mrbbc_method_frame (an alias's owner taken) still runs.
void emit_accessor_inline(Ctx &c, Shared &sh, int m, const std::string &ret, const std::string &argv, bool give = false) {
  const auto &acc = sh.accessors.at(m);
  const std::string sym = "@\"" + symbol_data(sh, acc.first) + "\"";
  c.line("(eval (call void &\"mrbbc_method_frame\" (const long 0)))");
  if (acc.second) {
    const std::string v = c.fresh();
    c.line("(let " + v + " (ptr unsigned_char) (offset " + argv + " " + std::to_string(kV()) + "))");
    c.line("(eval (call void &\"mrbbc_setiv_ic\" " + argv + " " + sym + " " + v + " " + ivar_ic(sh) + "))");
    c.line("(copy " + vsize() + " " + ret + " " + v + ")");
    return;
  }
  emit_getiv(c, ivar_ic(sh), ret, argv, sym, give);
}

// Returns whether the shared dispatcher ran the id (mrbbc_user_call_kw), which runs a native method's id too: the caller
// must not call the native hook again then, or a native method runs twice.
// The call of method number m with the IR arguments args (ret argv blk argc kw): its function, or for a body --prune-uncalled
// left out, NoMethodError on the receiver argv[0] (PRUNE_UNCALLED: only a send of a computed name gets there).
std::string method_call(Shared &sh, int m, const std::string &argv, const std::string &args) {
  if (m >= g_method_base && m < method_end(sh) && method_body(sh, m) != nullptr && sh.pruned.count(method_body(sh, m)) != 0)
    return "(eval (call void &\"mrbbc_no_method\" " + argv + " @\"" + symbol_data(sh, sh.method_names.at(method_body(sh, m))) + "\"))";
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "\" " + args + "))";
}

// The array of a fused argument (vargs_sites) made in dst: a literal's from its items' slot, and a parameter passed on
// (vargs_pass) from its slot when its caller fused it (mrbbc_vargs_make; else dst holds the array already).
// A rest parameter that is not made, passed on whole (vrest_pass_sites): the ask of an asked branch (mrbbc_vrest_ask, with
// the argument's register, a copy of R(rest), and the frame's extra registers), and the Array made in dst for any other
// path (mrbbc_vrest_make, which R(rest) keeps from then on). The names are the registers' (Ctx::reg's).
std::string vrest_pass_ask(const VargsArg &a) {
  auto r = [](unsigned i) { return "%" + std::to_string(kFirstReg + static_cast<int>(i)); };
  return "(eval (call void &\"mrbbc_vrest_ask\" (const long " + num(a.pos) + ") " + r(a.reg) + " " + r(a.vext) + "))";
}
std::string vrest_pass_make(const VargsArg &a, const std::string &dst) {
  auto r = [](unsigned i) { return "%" + std::to_string(kFirstReg + static_cast<int>(i)); };
  return "(eval (call void &\"mrbbc_vrest_make\" " + dst + " " + r(static_cast<unsigned>(a.vrest)) + " " + r(a.vext) + "))";
}

void emit_vargs_make(Ctx &c, const VargsArg &a, const std::string &dst) {
  if (a.vrest >= 0) {
    c.line(vrest_pass_make(a, dst));
  } else if (a.param < 0) {
    c.line("(eval (call void &\"mrbbc_ary_lit\" " + dst + " $\"" + a.slot + "\" (const long " + num(a.n) + ")))");
  } else {
    c.line("(eval (call void &\"mrbbc_vargs_make\" " + dst + " $\"" + a.slot + "\" " + c.vmask + " (const long " +
           num(1LL << a.param) + ")))");
  }
}

// Array arguments that do not escape (vargs_sites): before the branches of a call whose literal arrays were not made, the
// arrays are made in the argument vector (mrbbc_ary_lit of the items' slot) unless the id is one of the methods that take
// them as values (asked: the ids the branches ask; none when the shared dispatcher runs the call).
void emit_vargs_prelude(Ctx &c, const VargsCall &va, const std::string &id, const std::string &argv, const std::vector<int> &ids,
                        bool asked) {
  const std::string skip = "\"vs" + c.fresh().substr(1) + "\"";
  if (asked) {
    for (int m : ids) {
      if (va.ids.count(m) == 0) continue;
      const std::string h = c.fresh();
      c.line("(let " + h + " bool (eq int " + id + " (const int " + num(m) + ")))");
      c.line("(if " + h + " (then (goto " + skip + ")))");
    }
  }
  for (const VargsArg &a : va.args) {
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset " + argv + " " + num(static_cast<long long>(kV() * a.pos)) + "))");
    emit_vargs_make(c, a, va.recv ? c.reg(a.reg) : p);
    if (va.recv) c.line("(copy " + vsize() + " " + p + " " + c.reg(a.reg) + ")");
  }
  c.line("(label " + skip + ")");
}

// The requests of a branch that asks method m for its array arguments as values (mrbbc_vargs_ask: a position, the items).
// A parameter passed on (vargs_pass) asks only when its caller fused it (mrbbc_vargs_pass: the length and items of its slot).
std::string vargs_asks(const VargsCall &va, const std::string &vmask) {
  std::string out;
  for (const VargsArg &a : va.args) {
    if (a.vrest >= 0) {
      out += vrest_pass_ask(a) + " ";
      continue;
    }
    if (a.param >= 0) {
      out += "(eval (call void &\"mrbbc_vargs_pass\" (const long " + num(a.pos) + ") $\"" + a.slot + "\" " + vmask +
             " (const long " + num(1LL << a.param) + "))) ";
      continue;
    }
    out += "(eval (call void &\"mrbbc_vargs_ask\" (const long " + num(a.pos) + ") $\"" + a.slot + "\" (const long " +
           num(a.n) + "))) ";
  }
  return out;
}

// mret: the methods asked for their values (multi_ret), whose branch sets the cell first and the bool spread after.
// va: a call whose literal array arguments were not made (vargs_sites); the branches of va's ids ask for them as values.
bool flt_ret(Shared &sh, const mrb::Irep &body);
// whether the method numbered m is a program body that may return a Float unboxed (flt_ret)
// Float readers (docs/notes/mrbbc-pathb.md, "Float block results and Float readers"): a method of no parameters whose body
// only returns an instance variable (`def x = @x`, ENTER, GETIV, RETURN), as an attr_reader does. Such a body takes the
// caller's request (root_frame) and, asked, gives the double of a variable that holds its Float unboxed (emit_getiv's give,
// emit_reader_getiv) and leaves its return value alone. Its callers ask only when the call's value is read by a Float
// operator (fret_site's kFretAcc), the attr_reader's rule, so the variable's own box, made when a read needs a value, stays
// the only box of that Float.
bool fret_reader_body(const mrb::Irep &body) {
  if (!body.catches.empty() || !flt_inline() || g_no_ic) return false;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  std::size_t i = 0;
  if (i < insns.size() && insns[i].op == mrb::OP_ENTER) {
    if (insns[i].args.at(0) != 0) return false;
    ++i;
  }
  return insns.size() == i + 2 && insns[i].op == mrb::OP_GETIV && insns[i + 1].op == mrb::OP_RETURN && insns[i].ext == 0 &&
         insns[i + 1].args.at(0) == insns[i].args.at(0);
}
bool fret_reader(Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && sh.accessors.count(m) == 0 &&
         sh.pruned.count(sh.methods[m]) == 0 && fret_reader_body(*sh.methods[m]);
}
// The GETIV of such a body when its function took a request (c.fret): asked, the double of an unboxed variable is given
bool emit_reader_getiv(Ctx &c, const std::string &ic, const std::string &dst, const std::string &sym) {
  if (c.kind != Kind::Method || c.fret.empty() || !fret_reader_body(c.irep)) return false;
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + c.fret + " (const long 0)))");
  c.line("(if " + asked + " (then");
  emit_getiv(c, ic, dst, c.reg(0), sym, true);
  c.line(") (else");
  emit_getiv(c, ic, dst, c.reg(0), sym, false);
  c.line("))");
  return true;
}

bool fret_target(Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && sh.accessors.count(m) == 0 &&
         sh.pruned.count(sh.methods[m]) == 0 && flt_ret(sh, *sh.methods[m]);
}

bool emit_method_branches(Ctx &c, Shared &sh, const std::string &name, const std::string &id, const std::string &ret,
                          const std::string &argv, const std::string &blk, const std::string &argc, const std::string &kw,
                          const std::set<int> *mret = nullptr, const std::string &spread = "",
                          const VargsCall *va = nullptr) {
  std::vector<int> ids;
  auto named = sh.methods_named.find(name);
  if (named != sh.methods_named.end()) ids = named->second;
  // a run-time accessor of the name (attr_* of names known at run time) has the run-time reader's or writer's number
  const bool writer = !name.empty() && name.back() == '=';
  const std::string base = writer ? name.substr(0, name.size() - 1) : name;
  if (attr_ident(base)) {
    const int dyn = writer ? sh.dyn_writer : sh.dyn_reader;
    if (dyn >= 0) ids.push_back(dyn);
  }
  // a method define_method made has the define_method body's number, whatever its name (one known only at run time too)
  if (sh.dm_id >= 0) ids.push_back(sh.dm_id);
  if (va != nullptr) emit_vargs_prelude(c, *va, id, argv, ids, !(g_shared_dispatch && ids.size() > 1));
  const PblkSite *pb = pblk_take(c, name);  // a literal block whose closure is a record (pblk_sites)
  if (pb != nullptr) pblk_prelude(c, *pb, id, ids, !(g_shared_dispatch && ids.size() > 1));
  if (ids.empty()) return false;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    if (g_shared_dispatch && ids.size() > 1) {
      sh.user_call_kw = true;
      const std::string ok = c.fresh();
      c.line("(let " + ok + " bool (lt.s int (const int -1) " + id + "))");
      c.line("(if " + ok + " (then (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + ret + " " + argv +
             " " + blk + " " + argc + " " + kw + "))))");
      return true;
    }
  auto emit_range = [&](auto &self, std::size_t lo, std::size_t hi) -> void {
    if (hi - lo <= 3) {
      std::vector<int> closes;
      for (std::size_t i = lo; i < hi; ++i) {
        const int m = ids[i];
        std::string hit = c.fresh();
        c.line("(let " + hit + " bool (eq int " + id + " (const int " + num(m) + ")))");
        std::string call = method_call(sh, m, argv, ret + " " + argv + " " + blk + " " + argc + " " + kw);
        call = pblk_call(pb, m, ret + " " + argv + " " + blk + " " + argc + " " + kw, call);
        if (pb == nullptr && va == nullptr) call = spec_call(c, m, name, argc, ret + " " + argv + " " + blk + " " + argc + " " + kw, call);
        if (mret != nullptr && mret->count(m) != 0) {
          call = "(eval (call void &\"mrbbc_mret_ask\")) " + call + " (set " + spread + " (const bool 1))";
        }
        if (va != nullptr && va->ids.count(m) != 0) call = vargs_asks(*va, c.vmask) + call;
        if (c.fret_meth && c.fret_name == name && fret_target(sh, m)) call = "(eval (call void &\"mrbbc_fret_ask\")) " + call;
        call = sret_ask(c, m, name) + call;  // (objects a callee makes in its caller's slot)
        if (c.fret_acc && c.fret_name == name && fret_reader(sh, m)) call = "(eval (call void &\"mrbbc_fret_ask\")) " + call;
        if (sh.accessors.count(m) != 0) {
          c.line("(if " + hit + " (then");
          emit_accessor_inline(c, sh, m, ret, argv, c.fret_acc && c.fret_name == name);
          if (i + 1 == hi) {
            c.line("))");
          } else {
            c.line(") (else");
            closes.push_back(1);
          }
        } else if (i + 1 == hi) {
          c.line("(if " + hit + " (then " + call + "))");
        } else {
          c.line("(if " + hit + " (then " + call + ") (else");
          closes.push_back(1);
        }
      }
      for (std::size_t i = 0; i < closes.size(); ++i) c.line("))");
      return;
    }
    const std::size_t mid = lo + (hi - lo) / 2;
    std::string lt = c.fresh();
    c.line("(let " + lt + " bool (lt.s int " + id + " (const int " + num(ids[mid]) + ")))");
    c.line("(if " + lt + " (then");
    self(self, lo, mid);
    c.line(") (else");
    self(self, mid, hi);
    c.line("))");
  };
  emit_range(emit_range, 0, ids.size());
  return false;
}

// The argument vector and count of a call, as IR operands. A call with n arguments (k keyword pairs at R[a+n+1]) has them in
// a slot of its own named `key` (self, then the arguments, then the keyword hash), and the count is n. A splat (n = 15: the
// arguments are the elements of the array in R[a+1]) is built by the runtime: its vector is self then the elements, and the
// count is the array's length. A splat with keywords appends the keyword hash to the vector. `self` is the receiver's operand.
struct CallArgs {
  std::string argv, argc, kw;
};

CallArgs vrest_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned k);

CallArgs emit_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned n, unsigned k) {
  if (n == 15 && c.vrest_x != 0 && a + 1 == c.vrest_x) return vrest_call_args(c, key, self, a, k);
  CallArgs r;
  if (n == 15 && k != 0) {
    // a splat with keyword arguments (`f(*a, k: 1)`, a zsuper of a method with keyword parameters): the vector is self, the
    // elements, then the keyword hash (the k pairs at R[a+2], made into a hash in a slot, or the hash of a `**h`, k = 15)
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      const std::string h = key + "_kw";
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
      for (unsigned i = 0; i < k; ++i) {
        c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + 2 + 2 * i) + " " + c.reg(a + 3 + 2 * i) + "))");
      }
      kw = "$\"" + h + "\"";
    }
    r.kw = kw_flag_splat(c, k, a + 2);
    r.argv = c.fresh();
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv_kw\" " + self + " " +
           c.reg(a + 1) + " " + kw + "))");
    r.argc = c.fresh();
    c.line("(let " + r.argc + " long (call long &\"mrbbc_ary_len\" " + c.reg(a + 1) + "))");
    return r;
  }
  if (n == 15) {
    r.kw = kw_flag(c, 0, 0);
    r.argv = c.fresh();
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv\" " + self + " " + c.reg(a + 1) +
           "))");
    r.argc = c.fresh();
    c.line("(let " + r.argc + " long (call long &\"mrbbc_ary_len\" " + c.reg(a + 1) + "))");
    return r;
  }
  c.add_slot(key, kV() * argv_slots(n, k));
  emit_arg_vector(c, key, self, a, n);
  if (k != 0) emit_kwargs(c, key, n, a + n + 1, k);
  r.kw = kw_flag(c, k, a + n + 1);
  r.argv = "$\"" + key + "\"";
  r.argc = "(const long " + num(n) + ")";
  return r;
}

// The vector of a forwarding call `f(*a)` of a rest parameter that is not made (vrest_plan): R[a+1] holds the count, the
// elements are in the frame's extra registers, and mrbbc_vrest_argv makes them the vector (self in the register before them,
// the keyword hash after them). R[a+1] is read through a name of its own, so the caller can tell that nothing else read it.
CallArgs vrest_call_args(Ctx &c, const std::string &key, const std::string &self, unsigned a, unsigned k) {
  c.vrest_used = true;
  CallArgs r;
  const std::string rx = c.fresh(), ext = c.fresh();
  c.line("(let " + rx + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * (a + 1)) + "))");
  c.line("(let " + ext + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * c.vrest_ext) + "))");
  r.argv = c.fresh();
  if (k != 0) {
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      const std::string h = key + "_kw";
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
      for (unsigned i = 0; i < k; ++i) {
        c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + 2 + 2 * i) + " " + c.reg(a + 3 + 2 * i) + "))");
      }
      kw = "$\"" + h + "\"";
    }
    r.kw = kw_flag_splat(c, k, a + 2);
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_vrest_argv_kw\" " + self + " " + rx + " " +
           ext + " " + kw + "))");
  } else {
    r.kw = kw_flag(c, 0, 0);
    c.line("(let " + r.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_vrest_argv\" " + self + " " + rx + " " +
           ext + "))");
  }
  r.argc = c.fresh();
  c.line("(let " + r.argc + " long (call long &\"mrbbc_vrest_argc\" " + rx + "))");
  return r;
}

// The register after the arguments of a call: the block (SENDB, SSENDB, SUPER) is R[a+nreg+kreg+1], where a splat takes one
// register (mrb_bidx: n = 15 is one register) and the keyword pairs two each (a splat of keyword arguments, k = 15, one).
unsigned block_reg(unsigned a, unsigned n, unsigned k) {
  return a + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1;
}

// After a call that passes a block (SENDB, SSENDB): a break out of the block makes the call return its value, to dst, and
// the code goes on after the call. Any other pending exit passes through this frame as in emit_unwind_check.
void emit_block_site(Ctx &c, const std::string &dst, std::size_t next_pc) {
  // mrbbc_block_site: 1 for the break it took, -2 for another pending exit, which the unwind exit takes
  std::string s = c.fresh(), b = c.fresh(), p = c.fresh();
  c.line("(let " + s + " int (call int &\"mrbbc_block_site\" " + dst + " $\"frame\"))");
  c.line("(let " + b + " bool (eq int " + s + " (const int 1)))");
  c.line("(if " + b + " (then (goto " + (c.target ? c.target(next_pc) : lbl(next_pc)) + ")))");
  c.line("(let " + p + " bool (eq int " + s + " (const int -2)))");
  emit_unwind_exit(c, p);
}

// The call of a native method (its id, from the lookup) after the program's branches: mrbbc_native_user_call. A call with
// keyword arguments (k pairs, or a `**h` splat) passes their hash as one more positional argument (argv[argc+1], where
// emit_kwargs put it; mrbbc_native_user_call_kw counts it when the flag kw says the call gave keywords): what mruby's C API
// gives a function whose mrb_get_args format has no ':' (the hash is the last argument, as check_arity counts it too).
void emit_native_call(Ctx &c, const std::string &id, const std::string &ret, const std::string &argv, const std::string &blk,
                      const std::string &argc, const std::string &kw, unsigned k) {
  const std::string call =
      k == 0 ? "(eval (call void &\"mrbbc_native_user_call\" " + id + " " + ret + " " + argv + " " + blk + " " + argc + "))"
             : "(eval (call void &\"mrbbc_native_user_call_kw\" " + id + " " + ret + " " + argv + " " + blk + " " + argc + " " +
                   kw + "))";
  if (!g_module_mode) {
    c.line(call);
    return;
  }
  // a module: the runtime's dispatch runs only a number outside the module's own (another module's method, or a native
  // one), as the branches before this ran the module's own; a number below 0 (none found) it ignores
  const std::string below = c.fresh(), inside = c.fresh();
  c.line("(let " + below + " bool (lt.s int " + id + " (const int " + num(g_method_base) + ")))");
  c.line("(if " + below + " (then " + call + "))");
  c.line("(let " + inside + " bool (lt.s int " + id + " (const int " + num(method_end(c.sh)) + ")))");
  c.line("(if " + inside + " (then) (else " + call + "))");
}

// R[a] = R[a].new(R[a+1] .. R[a+n]) for a class: the instance is made (mrbbc_alloc, which raises for another receiver), its
// initialize runs with the arguments (mrbbc_find_init: none when the class has no initialize, and then no argument is
// allowed), and the instance is the value.
// blk: the register of a block given to new (`Klass.new(args) { ... }`), passed to initialize; empty for none. With one, the
// receiver must be a program class (mrbbc_new_blk_check): a builtin class's new would drop the block.
void emit_new_alloc(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk);
void emit_new(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk) {
  // the new of a class whose initialize is a simple one (esc_new_fast) runs without the call, and otherwise as below; a new
  // with a block always calls initialize
  const bool fast = blk.empty() && esc_new_fast(c, a, n, k);
  emit_new_alloc(c, sh, a, n, k, tag, blk);
  if (fast) c.line("))");
}

void emit_new_alloc(Ctx &c, Shared &sh, unsigned a, unsigned n, unsigned k, const std::string &tag, const std::string &blk) {
  if (!blk.empty()) c.line("(eval (call void &\"mrbbc_new_blk_check\" " + c.reg(a) + "))");
  if (n == 15) {
    // new with a splat (`Klass.new(x, *args)`: the arguments are the Array in R[a+1]): the instance is in a slot of its own,
    // and the argument vector is the instance then the elements (mrbbc_splat_argv), passed to initialize as a call's. The
    // builtin classes whose new the lowering runs with a fixed count are refused (mrbbc_alloc_splat).
    const std::string obj = "newobj" + tag;
    c.add_slot(obj, kV());
    c.line("(eval (call void &\"mrbbc_alloc_splat\" $\"" + obj + "\" " + c.reg(a) + "))");
    const CallArgs ca = emit_call_args(c, "newargv" + tag, "$\"" + obj + "\"", a, n, k);
    const std::string id = c.fresh();
    c.line("(let " + id + " int (call int &\"mrbbc_find_init\" " + ca.argv + " " + ca.argc + " " + ca.kw + "))");
    const std::string nb = blk.empty() ? nil_block(c, "newnil" + tag) : blk;
    const bool shared = emit_method_branches(c, sh, "initialize", id, c.reg(a), ca.argv, nb, ca.argc, ca.kw);
    if (sh.native_names.count("initialize") != 0 && !shared)
      emit_native_call(c, id, c.reg(a), ca.argv, nb, ca.argc, ca.kw, k);
    emit_unwind_check(c);
    c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + obj + "\")");
    return;
  }
  const std::string argv = "newargv" + tag;
  c.add_slot(argv, kV() * argv_slots(n, k));
  // Class.new(superclass) (or Class.new): a new anonymous class (mrbbc_class_new); any other receiver takes the path below
  if (k == 0 && n <= 2) {
    // mrbbc_new_kind: 1 for Class.new, 2 for Hash.new(default) (one argument), 3 for Array.new (up to two arguments: the
    // size and the value, or an Array to copy), 0 for any other receiver
    const std::string isc = c.fresh();
    c.line("(let " + isc + " int (call int &\"mrbbc_new_kind\" " + c.reg(a) + " (const long " + num(n) + ")))");
    const std::string iscb = c.fresh();
    c.line("(let " + iscb + " bool (eq int " + isc + " (const int 1)))");
    c.line("(if " + iscb + " (then");
    c.line("(eval (call void &\"mrbbc_class_new\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
           c.reg(n == 1 ? a + 1 : a) + "))");
    c.line(") (else");
    const std::string isab = c.fresh();
    c.line("(let " + isab + " bool (eq int " + isc + " (const int 3)))");
    c.line("(if " + isab + " (then");
    c.line("(eval (call void &\"mrbbc_array_new\" " + c.reg(a) + " (const long " + num(n) + ") " + c.reg(n >= 1 ? a + 1 : a) + " " +
           c.reg(n == 2 ? a + 2 : a) + "))");
    c.line(") (else");
    const std::string ishb = c.fresh();
    if (n == 1) {
      c.line("(let " + ishb + " bool (eq int " + isc + " (const int 2)))");
      c.line("(if " + ishb + " (then");
      c.line("(eval (call void &\"mrbbc_hash_new_dflt\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
      c.line(") (else");
    }
    c.line("(eval (call void &\"mrbbc_alloc\" $\"" + argv + "\" " + c.reg(a) + "))");
    emit_args(c, argv, a, n);
    const std::string kw0 = kw_flag(c, k, a + n + 1);
    std::string id0 = c.fresh();
    c.line("(let " + id0 + " int (call int &\"mrbbc_find_init\" $\"" + argv + "\" (const long " + num(n) + ") " + kw0 + "))");
    const std::string nb0 = blk.empty() ? nil_block(c, "newnil" + tag) : blk;
    const bool shared0 =
        emit_method_branches(c, sh, "initialize", id0, c.reg(a), "$\"" + argv + "\"", nb0, "(const long " + num(n) + ")", kw0);
    if (sh.native_names.count("initialize") != 0 && !shared0)
      emit_native_call(c, id0, c.reg(a), "$\"" + argv + "\"", nb0, "(const long " + num(n) + ")", kw0, 0);
    emit_unwind_check(c);
    c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + argv + "\")");
    if (n == 1) c.line("))");
    c.line("))");
    c.line("))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_alloc\" $\"" + argv + "\" " + c.reg(a) + "))");
  emit_args(c, argv, a, n);
  if (k != 0) emit_kwargs(c, argv, n, a + n + 1, k);
  const std::string kw = kw_flag(c, k, a + n + 1);
  std::string id = c.fresh();
  c.line("(let " + id + " int (call int &\"mrbbc_find_init\" $\"" + argv + "\" (const long " + num(n) + ") " + kw + "))");
  const std::string nb = blk.empty() ? nil_block(c, "newnil" + tag) : blk;
  const bool shared =
      emit_method_branches(c, sh, "initialize", id, c.reg(a), "$\"" + argv + "\"", nb, "(const long " + num(n) + ")", kw);
  // a native initialize is not a program method: the hook runs it (the program's branches ignore its id), the keywords as
  // its last argument (emit_native_call), unless the shared dispatcher ran it
  if (sh.native_names.count("initialize") != 0 && !shared)
    emit_native_call(c, id, c.reg(a), "$\"" + argv + "\"", nb, "(const long " + num(n) + ")", kw, k);
  emit_unwind_check(c);
  c.line("(copy " + vsize() + " " + c.reg(a) + " $\"" + argv + "\")");
}

// How a call of a method finds it. kDirect is an explicit receiver's call: a top-level method is private, so the call is
// refused or raises. kSend is send and __send__: any method of the receiver, a top-level one included. kPublic is public_send:
// a top-level method is a NoMethodError (private).
// kSelf is a plain call whose receiver is provably self (self_receiver): it is a direct call, but a private method is found too.
enum class SendMode { kDirect, kSend, kPublic, kSelf };

// The methods of the send family (send, __send__, public_send): the call's first argument is the name of the method.
bool send_family(const std::string &name, SendMode &mode) {
  if (name == "send" || name == "__send__") mode = SendMode::kSend;
  else if (name == "public_send") mode = SendMode::kPublic;
  else return false;
  return true;
}

// The operands of the instance_variable_* and const_get builtins (the codes of the runtime's mrbbc_ivar_dyn, enum
// mrbbc_ivar_op).
constexpr int kIvarGet = 0, kIvarSet = 1, kIvarDefined = 2;

bool is_jump_op(int op) {
  return op == mrb::OP_JMP || op == mrb::OP_JMPUW || op == mrb::OP_JMPIF || op == mrb::OP_JMPNOT || op == mrb::OP_JMPNIL;
}

bool unknown_const_value(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                         std::uint32_t reg, int depth = 0);

// Whether every value a local variable register R[reg] of irep is ever given is an unknown constant's (unknown_const_value):
// each instruction that names R[reg] first is a MOVE whose source is one at that point, there is at least one, R[reg] is no
// parameter (above those OP_ENTER takes, and the block's register), and no block below irep assigns an outer variable
// (SETUPVAR). `zs = Zlib::Inflate.new(-15); data = zs.inflate(data)` in optcarrot's zip_extract is that shape. (A read
// before the assignment would be nil; its send refuses at run time too, rather than NoMethodError.)
bool unknown_const_local(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::uint32_t reg,
                         int depth) {
  if (reg == 0 || insns.empty()) return false;
  if (insns[0].op == mrb::OP_ENTER && insns[0].ext == 0 && !insns[0].args.empty()) {
    const std::uint32_t aspec = insns[0].args[0];
    const std::uint32_t params = ((aspec >> 18) & 0x1f) + ((aspec >> 13) & 0x1f) + ((aspec >> 12) & 0x1) +
                                 ((aspec >> 7) & 0x1f) + ((aspec >> 2) & 0x1f) + ((aspec >> 1) & 0x1);
    if (reg <= params + 1) return false;
  }
  for (const mrb::Irep &child : irep.reps) {
    if (subtree_has(child, [](const mrb::Insn &i) { return i.op == mrb::OP_SETUPVAR; })) return false;
  }
  bool any = false;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &w = insns[i];
    if (ext_prefix(w) || w.args.empty() || w.args[0] != reg) continue;
    if (w.op != mrb::OP_MOVE || w.args.size() < 2 || w.args[1] == reg) return false;
    if (!unknown_const_value(sh, irep, insns, i, w.args[1], depth + 1)) return false;
    any = true;
  }
  return any;
}

// Whether R[reg] at insns[idx] holds a value that a GETCONST of a constant the program never defines (CLASS, MODULE,
// SETCONST or SETMCNST of the name) gives, directly, through a nested constant of it (`Zlib::Inflate`, GETMCNST), as the
// receiver of a chain of sends (`Rails.logger.warn(...)`), or through a local variable that only such values are assigned
// (unknown_const_local): the instruction that last wrote R[reg] is found back in the same straight-line code (no jump into
// it, the instructions in between write only higher registers, as the arguments of a call do). Such a GETCONST raises
// NameError in a closed world unless the runtime itself has the constant (a core or host class), so a send on the value is
// lowered as a run-time refusal (mrbbc_send_unknown_const) rather than refused: `Rails.logger` in a method a production
// build never calls.
bool unknown_const_value(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                         std::uint32_t reg, int depth) {
  if (depth > 8) return false;
  std::size_t j = idx;
  while (j > 0) {
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) return false;
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] > reg) continue;
    if (w.args[0] != reg) return false;
    for (const mrb::Insn &in : insns) {
      if (!is_jump_op(in.op)) continue;
      const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
      const std::size_t t = jump_target(in, s16(off));
      if (t > w.pc && t <= insns[idx].pc) return false;
    }
    if (w.op == mrb::OP_GETCONST) return sh.const_names.count(sym_at(irep, w.args.at(1), w.pc)) == 0;
    if (w.op == mrb::OP_SEND || w.op == mrb::OP_SEND0 || w.op == mrb::OP_SENDB || w.op == mrb::OP_GETMCNST)
      return unknown_const_value(sh, irep, insns, j, reg, depth + 1);
    if (w.op == mrb::OP_MOVE && w.args.size() >= 2) return unknown_const_local(sh, irep, insns, w.args[1], depth + 1);
    return false;
  }
  return false;
}

// The host constant (File, Dir, IO, FileUtils, Process or Open3) that R[reg] holds at insns[idx], or "": the instruction that last wrote
// R[reg], found back in the same straight-line code as unknown_const_value finds it, is a GETCONST of that name (which the
// program does not define) or a GETMCNST of it on an OCLASS (`::File`). A send on it of a class method the runtime has
// (host_class_method) is lowered as the host's call (mrbbc_host_const_send).
std::string host_const_name(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                            std::uint32_t reg) {
  std::size_t j = idx;
  while (j > 0) {
    const mrb::Insn &w = insns[--j];
    if (is_jump_op(w.op)) return "";
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] > reg) continue;
    if (w.args[0] != reg) return "";
    for (const mrb::Insn &in : insns) {
      if (!is_jump_op(in.op)) continue;
      const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
      const std::size_t t = jump_target(in, s16(off));
      if (t > w.pc && t <= insns[idx].pc) return "";
    }
    if (w.op != mrb::OP_GETCONST && w.op != mrb::OP_GETMCNST) return "";
    const std::string name = sym_at(irep, w.args.at(1), w.pc);
    if (name != "File" && name != "Dir" && name != "IO" && name != "FileUtils" && name != "Process" && name != "Open3" &&
        name != "Base64" && name != "SecureRandom")
      return "";
    if (sh.const_names.count(name) != 0) return "";
    if (w.op == mrb::OP_GETMCNST) {
      // `::File`: the OCLASS right before it put Object in the same register
      if (j == 0 || insns[j - 1].op != mrb::OP_OCLASS || insns[j - 1].args.empty() || insns[j - 1].args[0] != reg) return "";
    }
    return name;
  }
  return "";
}

// The class methods of File, Dir and FileUtils that the host's call (mrbbc_host_const_send) runs, by the argument count
// (15: a splat). The other forms of these names (File.basename of one argument, File.read, exist?, ...) are lowered
// elsewhere, and a name not here is a run-time refusal (mrbbc_send_unknown_const, NoMethodError for a name CRuby's class
// does not have either).
bool host_class_method(const std::string &cls, const std::string &name, unsigned n, unsigned k) {
  const bool any = n >= 1;  // one or more paths, or a splat
  if (cls == "Base64") {
    return (k == 0 && n == 1 && (name == "encode64" || name == "strict_encode64" || name == "decode64" ||
                                 name == "strict_decode64" || name == "urlsafe_decode64")) ||
           (k <= 1 && n == 1 && name == "urlsafe_encode64");
  }
  if (cls == "SecureRandom") {
    return (k == 0 && n <= 1 && (name == "hex" || name == "random_bytes" || name == "base64" || name == "random_number")) ||
           (k == 0 && n <= 2 && name == "urlsafe_base64") ||
           (k <= 1 && n <= 1 && name == "alphanumeric") ||
           (k == 0 && n == 0 && name == "uuid");
  }
  if (k != 0) return false;
  if (cls == "File") {
    return (name == "dirname" && (n == 1 || n == 2)) || (name == "basename" && n == 2) || name == "join" ||
           (name == "split" && n == 1) || ((name == "expand_path" || name == "absolute_path") && (n == 1 || n == 2)) ||
           ((name == "absolute_path?" || name == "size" || name == "size?" || name == "zero?" || name == "empty?" ||
             name == "symlink?" || name == "readlines" || name == "realpath" || name == "stat" || name == "lstat" ||
             name == "mtime" ||
             name == "atime") && n == 1) ||
           (name == "utime" && n >= 2) ||
           ((name == "delete" || name == "unlink") && n != 0) || (name == "rename" && n == 2) || (name == "chmod" && any && n != 1);
  }
  if (cls == "Dir") {
    return ((name == "entries" || name == "children" || name == "rmdir" || name == "delete" || name == "unlink" ||
             name == "empty?" || name == "glob") && n == 1) ||
           (name == "mkdir" && (n == 1 || n == 2)) || ((name == "pwd" || name == "getwd") && n == 0) || (name == "[]" && any);
  }
  if (cls == "FileUtils") {
    return ((name == "mkdir_p" || name == "makedirs" || name == "mkpath" || name == "rm_rf" || name == "rm_r" ||
             name == "rmtree" || name == "rm_f" || name == "rm" || name == "remove" || name == "touch" || name == "mkdir") &&
            n == 1) ||
           ((name == "mv" || name == "move" || name == "cp" || name == "copy") && n == 2) ||
           ((name == "pwd" || name == "getwd") && n == 0);
  }
  return false;
}

bool unknown_const_recv(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx) {
  const mrb::Insn &in = insns[idx];
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SENDB) return false;
  return unknown_const_value(sh, irep, insns, idx, in.args.at(0));
}

// A load or a move, the only instructions allowed between a LOADSELF and the call that self_receiver looks at.
bool is_load_or_move(int op) {
  switch (op) {
    case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4:
    case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI__1: case mrb::OP_LOADI8:
    case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADINEG: case mrb::OP_LOADNIL: case mrb::OP_LOADSYM:
    case mrb::OP_LOADL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
    case mrb::OP_MOVE: case mrb::OP_STRING:
      return true;
    default:
      return false;
  }
}

// Whether the receiver register of the call at insns[idx] is self: LOADSELF wrote it, and only loads and moves that do not
// write or read it come between that LOADSELF and the call, with no jump landing in between. `self.value = 4` is that shape
// (LOADSELF, LOADI, SEND), and a private method may be called on self (Ruby 2.7 and later). Anything else is not self.
bool self_receiver(const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  for (std::size_t j = idx; j-- > 0;) {
    const mrb::Insn &in = insns[j];
    if (in.op == mrb::OP_LOADSELF && in.args[0] == reg) {
      for (const mrb::Insn &jmp : insns) {
        if (!is_jump_op(jmp.op)) continue;
        for (std::size_t k = 0; k < jmp.args.size() && k < 2; ++k) {
          const std::size_t t = jump_target(jmp, s16(jmp.args[k]));
          if (t > in.pc && t <= insns[idx].pc) return false;
        }
      }
      return true;
    }
    if (!is_load_or_move(in.op)) return false;
    for (const std::uint32_t r : in.args) {
      if (r == reg) return false;
    }
  }
  return false;
}

// The name a send's first argument register reg holds when a LOADSYM or a STRING loaded it before the call (`obj.send(:foo)`,
// `obj.public_send("foo")`), as the name in `name`: true only when every path to the call runs that load. The load is the
// nearest instruction before the call that sets reg; the instructions between it and the call are not jumps and set only
// registers above reg (a write to reg or below could be a multi-register write from there), and no jump lands on them.
// Otherwise false, and the call dispatches on the name's value at run time (lower_send_family).
bool literal_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                  std::string &name) {
  std::size_t j = idx;
  bool found = false;
  while (j-- > 0) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] == reg) {
      found = true;
      break;
    }
  }
  if (!found) return false;
  const mrb::Insn &ld = insns[j];
  if (ld.op != mrb::OP_LOADSYM && ld.op != mrb::OP_SYMBOL && ld.op != mrb::OP_STRING && ld.op != mrb::OP_FSTRING) return false;
  for (std::size_t t = j + 1; t < idx; ++t) {
    const mrb::Insn &m = insns[t];
    if (is_jump_op(m.op)) return false;
    if (ext_prefix(m) || m.args.empty()) continue;
    if (m.args[0] <= reg) return false;
  }
  for (const mrb::Insn &in : insns) {
    if (!is_jump_op(in.op)) continue;
    const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
    const std::size_t target = jump_target(in, s16(off));
    if (target > ld.pc && target <= insns[idx].pc) return false;
  }
  if (ld.op == mrb::OP_LOADSYM) {
    name = sym_at(irep, ld.args.at(1), ld.pc);
  } else {
    const mrb::Pool &k = pool_at(irep, ld.args.at(1), ld.pc);
    if (k.kind != mrb::Pool::Kind::Str) return false;
    name = k.s;
  }
  return true;
}

// Moves the arguments of a send down one register (R[a+2] .. R[a+n] and the block after them to R[a+1] ..), over its name: a
// call of n counts the name, so after the move the call is of the method with receiver R[a] and n-1 arguments.
void drop_name(Ctx &c, unsigned a, unsigned n, bool has_blk) {
  const unsigned last = a + n + (has_blk ? 1 : 0);
  for (unsigned r = a + 2; r <= last; ++r) c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
}

// The builtins lower_send runs for a name with n arguments, without a block or keywords (zero_arg_method, binary_method,
// reflection_method, mod_query_method, str1_method, str_chomp_method, str_idx_method, acc_method in their ranges, <<,
// round, join with a separator, and new): the candidates of a dynamic name that are not program methods.
// The methods of mrbbc_set_send (by name, at run time): Ruby 4.0's core Set (add, add?, delete?, subset?, superset?, ...),
// to_set, eql?, Array#union/difference/intersection, and Mutex's and Monitor's (synchronize with a block, lock, unlock, ...)
// of a program on one thread; whether the call's shape is one of theirs.
bool set_send_method(const std::string &name, unsigned n, unsigned k, bool has_blk) {
  if (k != 0 || n == 15) return false;
  if (name == "synchronize" || name == "mon_synchronize") return n == 0 && has_blk;
  if (has_blk) return name == "to_set" && n == 0;
  if (name == "to_set" || name == "lock" || name == "unlock" || name == "try_lock" || name == "locked?" ||
      name == "owned?" || name == "mon_enter" || name == "mon_exit" || name == "mon_try_enter" || name == "mon_locked?" ||
      name == "mon_owned?" || name == "mon_initialize")
    return n == 0;
  if (name == "add" || name == "add?" || name == "delete?" || name == "subset?" || name == "superset?" ||
      name == "proper_subset?" || name == "proper_superset?" || name == "disjoint?" || name == "subtract" ||
      name == "eql?")
    return n == 1;
  if (name == "union" || name == "difference" || name == "intersection") return n <= 14;
  // merge of one argument is a Hash's or a Set's (mrbbc_hash_merge); of more, a Set's
  if (name == "merge") return n >= 2 && n <= 14;
  return false;
}

bool lowered_builtin(const std::string &name, unsigned n) {
  int code = 0, op = 0, which = 0;
  if (n == 0 && (zero_arg_method(name, code) || str_mut_method(name, which))) return true;
  if (n == 1 && (binary_method(name, op) || reflection_method(name, which) || mod_query_method(name, which) ||
                 str1_method(name, which) || name == "<<" || name == "key?"))
    return true;
  int acode = 0;
  unsigned alo = 0, ahi = 0;
  if (acc_method(name, acode, alo, ahi) && n >= alo && n <= ahi) return true;
  if ((name == "round" || name == "scrub" || name == "scrub!") && n <= 1) return true;
  if (name == "join" && n <= 1) return true;
  if ((name == "chomp" || name == "chomp!") && n <= 1) return true;
  if (n >= 1 && n <= 2 && str_idx_method(name, which)) return true;
  if (n >= 1 && n <= 2 && str_just_method(name, which)) return true;
  if (n == 2 && name == "setbyte") return true;
  if (n == 2 && name == "const_defined?") return true;
  if (name == "tap" && n == 0) return true;
  if (name == "start_with?" || name == "end_with?") return true;
  return name == "new" && n < 15;
}

// A Hash default proc (Hash.new { }) outlives the call that makes it, while its block is a closure of the frame that made it
// (mrbbc_block). The block is closed when its body needs no such frame: it reads and writes no local of that frame
// (GETUPVAR, SETUPVAR), yields to none (BLKPUSH), makes no block (BLOCK) and leaves by no RETURN_BLK or BREAK. Its unwind
// checks compare the frame's address only (mrbbc_unwind_take), so a stale address is never read.
// Whether a default proc of Hash.new (or the block of Array.new) can be the block: it returns, breaks and passes the block of
// its creator through no more than a block can. Its reads and writes of the creator's locals and its own blocks are fine: the
// creator's frame is on the heap (makes_frame_closure), and the closure owns it (mrbbc_clo_own_top, mrbbc_clo_own_nested).
bool hash_default_closed(const mrb::Irep &body) {
  for (const mrb::Insn &in : mrb::decode_iseq(body)) {
    if (in.op == mrb::OP_BLKPUSH || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_BREAK) return false;
  }
  return true;
}

// Whether the block of the SENDB at insns[idx] is closed (hash_default_closed): the nearest BLOCK before it that writes R[blk].
// A block that is not made by a BLOCK before the call (a block passed from a yield) is not closed.
bool send_block_closed(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned blk) {
  for (std::size_t j = idx; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (p.op == mrb::OP_BLOCK && !p.args.empty() && p.args[0] == blk) return hash_default_closed(child_at(irep, p.args[1], p.pc));
  }
  return false;
}

// The methods of CRuby's uri library that a program reading the constant URI (or calling URI(...)) has lowered, with n
// arguments (mrbbc_uri_send): the module's (URI.parse, join, the www-form codecs, regexp), URI::DEFAULT_PARSER's (escape,
// unescape, make_regexp) and a URI's readers and setters. path, to_s, ==, +, merge, merge! and a one-argument join are the
// generic builtins' (the runtime hands a URI receiver to the URI code). A program without URI keeps these names refused: a
// request's host or a configuration's port is no URI. A URI's user (its reader) is not lowered: in Discourse that name is
// a User's far more often than a URI's.
bool uri_method(const std::string &name, unsigned n) {
  static const char *const readers[] = {"scheme", "host", "hostname", "port", "password", "userinfo", "query",
                                        "fragment", "opaque", "request_uri", "absolute?", "absolute", "relative?",
                                        "hierarchical?", "normalize", "normalize!", "default_port", "authority", "origin",
                                        "to_str", "decoded_user", "decoded_password"};
  static const char *const setters[] = {"scheme=", "host=", "hostname=", "port=", "path=", "query=", "fragment=",
                                        "user=", "password=", "userinfo=", "opaque="};
  static const char *const codecs[] = {"encode_www_form", "encode_www_form_component", "decode_www_form",
                                       "decode_www_form_component", "encode_uri_component", "decode_uri_component",
                                       "escape", "unescape"};
  if (n == 0) {
    for (const char *r : readers)
      if (name == r) return true;
  }
  if (n == 1) {
    for (const char *w : setters)
      if (name == w) return true;
  }
  if (n == 1 || n == 2) {
    for (const char *w : codecs)
      if (name == w) return true;
  }
  if (n == 1 && name == "parse") return true;
  if (n <= 1 && (name == "regexp" || name == "make_regexp")) return true;
  return n >= 2 && n <= 14 && name == "join";
}

// R[a] = R[a].name(R[a+1] .. R[a+n]) with an explicit receiver (SEND0, SEND, and SENDB with the block in R[a+n+1]). The
// program's methods of the name are looked up on the receiver's class (mrbbc_find_send), one branch per method of the name; when the
// receiver has none of them, the builtin of the name runs (new, and the SEND0 and binary methods), or else NoMethodError.
// Lookup enforces visibility for explicit receiver calls, including the program's top-level methods.
// define_method(name) { ... } (or define_method(name, body)) and define_singleton_method (singleton) on the receiver R[a],
// the name in R[a+1] (mrbbc_define_method; the program defines no method of that name). A literal block (Shared::dm_sites)
// gives the method's arity, read from its parameters; any other body (a block value, a lambda) is the runtime's (-1). vis is
// the visibility slot of the body (a class body's own; "(const long 0)" for public). The value is the name's Symbol.
void lower_define_method(Ctx &c, Shared &sh, const mrb::Insn &in, const std::string &name, unsigned a, unsigned n,
                         bool has_blk, bool singleton, const std::string &vis) {
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " + std::to_string(in.pc) +
                  ")");
  };
  if (sh.dm_id < 0) throw std::runtime_error("malformed: define_method without its body (pc " + std::to_string(in.pc) + ")");
  const unsigned body = has_blk ? block_reg(a, n, 0) : a + 2;
  long min = -1, max = -1;
  bool kd = false;  // the literal block has keyword parameters: the call's keywords are its (mrbbc_dm_kw)
  auto site = has_blk ? sh.dm_sites.find({&c.irep, in.pc}) : sh.dm_sites.end();
  if (site != sh.dm_sites.end()) {
    Params lp;
    const std::vector<mrb::Insn> b = mrb::decode_iseq(*site->second);
    const bool enter = !b.empty() && b[0].op == mrb::OP_ENTER;
    if (enter && !body_params(*site->second, lp)) refuse("with a block whose parameters are not read is not lowered yet");
    if (lp.noblock) refuse("with a block of a &nil parameter is not lowered yet");
    min = lp.req + lp.post;
    max = lp.rest != 0 ? -1 : lp.len();
    kd = lp.kd != 0 || lp.kdict;
  }
  const std::string shadow = sh.dm_dynamic ? "@\"mrbbc_dyn_shadow\"" : "(const long 0)";
  c.line("(eval (call void &\"mrbbc_define_method\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(body) +
         " (const int " + num(sh.dm_id) + ") (const long " + num(min) + ") (const long " + num(max) + ") (const int " +
         num((singleton ? 1 : 0) | (kd ? 2 : 0)) + ") " + vis + " " + shadow + "))");
}

// FILE_READ_IO: the runtime's methods of a File that File.open read whole (mrbrt.c's file_io_methods). Their ids are no program
// method's, so a call of one that dispatches hands its id to mrbbc_native_user_call, as a native method's does.
bool file_io_read(const std::string &name) {
  static const std::set<std::string> names = {"getbyte", "readbyte", "eof?", "eof",  "pos",      "tell",
                                              "pos=",    "seek",     "size", "read", "readline", "each_line"};
  return names.count(name) != 0;
}

void lower_send(Ctx &c, Shared &sh, const mrb::Insn &in, const std::string &name, unsigned a, unsigned n, unsigned k,
                bool has_blk, SendMode mode = SendMode::kDirect, const std::string &sfx = "", bool closed_blk = false) {
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                  std::to_string(in.pc) + ")");
  };
  // a send's dispatch also reaches the program's top-level methods (kSend, kPublic): they are the program's defs too
  bool native = sh.native_names.count(name) != 0;
  // (a name only a run-time accessor may answer dispatches too, see below)
  bool dispatch = sh.defined.count(name) != 0 || native;
  // a class method of File, Dir or FileUtils (host_class_method) on that constant (host_const_name): the host's call. Its
  // arguments' conversions run no program code (a path is a String), so there is no unwind check. The program's instance
  // methods of the name (dispatch) do not take it: the class's own singleton method comes first in the lookup (Prism's
  // Location#join next to File.join).
  if (!native && !has_blk && k <= 1 && mode == SendMode::kDirect && !sh.host_const_recv.empty() &&
      host_class_method(sh.host_const_recv, name, n, k)) {
    const CallArgs ca = emit_call_args(c, "hcargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    sh.shadow.insert(name);
    if (k == 0) {
      c.line("(eval (call void &\"mrbbc_host_const_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" +
             symbol_data(sh, name) + "\"))");
    } else {
      c.line("(eval (call void &\"mrbbc_host_const_send_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(a + n + 1) + " " + c.reg(a + n + 2) + " @\"" + symbol_data(sh, name) + "\"))");
    }
    return;
  }
  if ((name == "to_enum" || name == "enum_for") && !dispatch && !has_blk && k == 0 && n <= 14) {
    const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_to_enum\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
    emit_unwind_check(c);
    return;
  }
  // obj.singleton_class.alias_method(new, old) (singleton_alias_site): singleton_class leaves obj in R[a], and alias_method
  // aliases obj's singleton method (mrbbc_alias_singleton_dyn; the value is the new name's Symbol, CRuby's)
  if (name == "singleton_class" && !dispatch && sh.singleton_class_sites.count({&c.irep, in.pc}) != 0) return;
  // remove_method of names, class_eval of a self-free literal block and define_method on obj.singleton_class: obj's singleton
  // methods (mrbbc_remove_singleton; the block run with obj as self, its defs singleton methods of obj; define_singleton_method)
  {
    auto scl = sh.singleton_calls.find({&c.irep, in.pc});
    if (scl != sh.singleton_calls.end() && !dispatch) {
      if (scl->second == kSclRemove || scl->second == kSclPrepend) {
        const CallArgs ca = emit_call_args(c, "rmargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
        c.line("(eval (call void &\"" + std::string(scl->second == kSclRemove ? "mrbbc_remove_singleton" : "mrbbc_prepend_singleton") +
               "\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
        return;
      }
      if (scl->second == kSclEval && has_blk) {
        c.line("(eval (call void &\"mrbbc_instance_eval\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(block_reg(a, 0, 0)) + "))");
        emit_block_site(c, c.reg(a), in.pc + in.len);
        return;
      }
      if (scl->second == kSclDefine && name == "define_method") {
        lower_define_method(c, sh, in, "define_singleton_method", a, n, has_blk, true, "(const long 0)");
        return;
      }
    }
  }
  if (name == "alias_method" && !dispatch && sh.singleton_alias_sites.count({&c.irep, in.pc}) != 0) {
    c.line("(eval (call void &\"mrbbc_alias_singleton_dyn\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(a + 2) + " @\"mrbbc_dyn_shadow\"))");
    return;
  }
  // recv.define_method(name) { ... } and recv.define_singleton_method (a program that defines neither): see lower_define_method
  if ((name == "define_method" || name == "define_singleton_method") && !dispatch && k == 0 &&
      ((n == 1 && has_blk) || (n == 2 && !has_blk))) {
    lower_define_method(c, sh, in, name, a, n, has_blk, name == "define_singleton_method", "(const long 0)");
    return;
  }
  // Class.new(superclass) { ... } and Struct.new(:a, ...) { ... } (class_exec_site): the new class, then its block run with
  // the class as self and its argument (mrbbc_class_new_blk, mrbbc_class_exec); a break out of the block is the call's value
  if (name == "new" && has_blk && k == 0 && !dispatch && sh.class_exec_sites.count({&c.irep, in.pc}) != 0) {
    const unsigned breg = block_reg(a, n, 0);
    const auto site = sh.struct_sites.find({&c.irep, in.pc});
    if (site != sh.struct_sites.end() && site->second.size() == n) {
      c.line("(eval (call void &\"mrbbc_struct_new\" " + c.reg(a) + "))");
      for (const auto &m : site->second) {
        c.line("(eval (call void &\"mrbbc_struct_member\" " + c.reg(a) + " @\"" + symbol_data(sh, std::get<0>(m)) +
               "\" @\"" + symbol_data(sh, std::get<0>(m) + "=") + "\" @\"" + symbol_data(sh, "@" + std::get<0>(m)) +
               "\" (const long " + num(std::get<1>(m)) + ") (const long " + num(std::get<2>(m)) + ")))");
      }
      c.line("(eval (call void &\"mrbbc_class_exec\" " + c.reg(a) + " " + c.reg(breg) + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_class_new_blk\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
             c.reg(n == 1 ? a + 1 : a) + " " + c.reg(breg) + "))");
    }
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // Data.define(:a, ...) of literal members (Shared::data_sites): the class (mrbbc_data_define, which checks the receiver is
  // the builtin Data), each member's reader, then the literal block run as a class block (mrbbc_class_exec)
  if (name == "define" && k == 0 && sh.data_sites.count({&c.irep, in.pc}) != 0) {
    const auto &members = sh.data_sites.at({&c.irep, in.pc});
    c.line("(eval (call void &\"mrbbc_data_define\" " + c.reg(a) + " " + c.reg(a) + "))");
    for (const auto &m : members) {
      c.line("(eval (call void &\"mrbbc_data_member\" " + c.reg(a) + " @\"" + symbol_data(sh, m.first) + "\" (const long " +
             num(m.second) + ")))");
    }
    if (has_blk) {
      c.line("(eval (call void &\"mrbbc_class_exec\" " + c.reg(a) + " " + c.reg(block_reg(a, n, 0)) + "))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
    }
    return;
  }
  // members (of a Data or Struct class or instance) and Data#with of keyword arguments, of a program that defines neither
  // (mrbbc_data_members, mrbbc_data_with: NoMethodError for another receiver)
  if (!dispatch && !has_blk && n == 0 && k == 0 && name == "members") {
    sh.shadow.insert(name);
    c.line("(eval (call void &\"mrbbc_data_members\" " + c.reg(a) + " " + c.reg(a) + "))");
    return;
  }
  if (!dispatch && !has_blk && name == "with" && n != 15 && k != 15) {
    sh.shadow.insert(name);
    const CallArgs ca = emit_call_args(c, "withargv" + std::to_string(in.pc), c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_data_with\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + "))");
    return;
  }
  // class_eval, module_eval, class_exec and module_exec with a literal block (Shared::eval_sites): the block runs with the
  // receiver as self (mrbbc_eval_blk: a class or module, NoMethodError otherwise), and its value is the call's
  {
    auto ev = sh.eval_sites.find({&c.irep, in.pc});
    if (ev != sh.eval_sites.end() && has_blk && k == 0 && n != 15 && !dispatch) {
      const CallArgs ca = emit_call_args(c, "evargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
      c.line("(eval (call void &\"mrbbc_eval_blk\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
             c.reg(block_reg(a, n, 0)) + " (const int " + num(ev->second) + ") @\"" + symbol_data(sh, name) + "\"))");
      emit_block_site(c, c.reg(a), in.pc + in.len);
      return;
    }
  }
  // class_eval, module_eval, class_exec and module_exec of any receiver with a block that is not a class block (a block value,
  // `k.class_eval(&blk)`, or a literal block of a receiver the lowering does not know): the block runs with the receiver as
  // self, as instance_exec's does (mrbbc_eval_blk_val: a class or module, NoMethodError otherwise); a def in it stays refused
  if ((name == "class_eval" || name == "module_eval" || name == "class_exec" || name == "module_exec") && has_blk &&
      k == 0 && !dispatch && ((name == "class_exec" || name == "module_exec") || n == 0)) {
    const CallArgs ca = emit_call_args(c, "evargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
    const int ek = name == "class_exec" || name == "module_exec" ? kEvalClassExec : kEvalClass;
    c.line("(eval (call void &\"mrbbc_eval_blk_val\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, 0)) + " (const int " + num(ek) + ") @\"" + symbol_data(sh, name) + "\"))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // instance_exec(args) { ... } (a block value too, a splat of arguments; no keywords): the block runs with the receiver as
  // self and gets the arguments (mrbbc_instance_exec); its value is the call's
  // with keyword arguments: mrbbc_instance_exec_kw runs a block (its keyword parameters take them), or gives the number of the
  // program method of a Method block, which is called here with the keyword flag
  if (name == "instance_exec" && has_blk && k != 0 && !dispatch) {
    const CallArgs ca = emit_call_args(c, "ieargv" + std::to_string(in.pc), c.reg(a), a, n, k);
    const std::string id = c.fresh(), go = c.fresh();
    sh.param_shapes = true;
    sh.user_call_kw = true;
    c.line("(let " + id + " int (call int &\"mrbbc_instance_exec_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, k)) + " " + ca.kw + " @\"mrbbc_blk_shapes\"))");
    const std::string nb = nil_block(c, "ienil" + std::to_string(in.pc));
    c.line("(let " + go + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + go + " (then) (else (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           nb + " " + ca.argc + " " + ca.kw + "))))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  if (name == "instance_exec" && has_blk && k == 0 && !dispatch) {
    const CallArgs ca = emit_call_args(c, "ieargv" + std::to_string(in.pc), c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_instance_exec\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " +
           c.reg(block_reg(a, n, 0)) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  // Array#sort! (no block) and Array#push(*ary) (the arguments as one Array) of a name the program does not define: the
  // receiver must be an Array (NoMethodError otherwise; mrbbc_ary_sort_bang, mrbbc_ary_push_splat)
  if (!dispatch && !has_blk && k == 0) {
    if (name == "sort!" && n == 0) {
      c.line("(eval (call void &\"mrbbc_ary_sort_bang\" " + c.reg(a) + " " + c.reg(a) + "))");
      return;
    }
    if (name == "push" && n == 15) {
      c.line("(eval (call void &\"mrbbc_ary_push_splat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
      return;
    }
  }
  // recv.call(args, **kw) of a block value or a Method (Proc#call with keyword arguments): mrbbc_call_kw runs a block (its
  // keyword parameters take them), or gives the number of the program method of a Method, called here with the keyword flag
  if (name == "call" && k != 0 && !has_blk && !dispatch) {
    const CallArgs ca = emit_call_args(c, "ckargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    const std::string id = c.fresh(), go = c.fresh();
    sh.param_shapes = true;
    sh.user_call_kw = true;
    c.line("(let " + id + " int (call int &\"mrbbc_call_kw\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + c.reg(a) +
           " " + ca.kw + " @\"mrbbc_blk_shapes\"))");
    const std::string nb = nil_block(c, "cknil" + std::to_string(in.pc) + sfx);
    c.line("(let " + go + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + go + " (then) (else (eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           nb + " " + ca.argc + " " + ca.kw + "))))");
    emit_unwind_check(c);
    return;
  }
  int code = 0, op = 0;
  // A regex literal is compiled to `compile` (the Regexp class's alias of new, with the same arguments): it is lowered as new
  // when its receiver is the builtin Regexp (mrbbc_regexp_compile_check); any other receiver's compile is refused by the
  // runtime's NoMethodError, which a program class's compile method would take the place of otherwise.
  const bool is_compile = name == "compile" && !has_blk && n >= 1 && n <= 3 && k == 0;  // 3: /.../n (its "n")
  // new with arguments and a block (`NavigationDestination.new(id: :x, ...) { |guardian| ... }`): the block goes to the
  // program class's initialize (emit_new; mrbbc_new_blk_check refuses a builtin class's at run time). A Struct.new site with
  // a block stays refused here (struct_sites), and the zero-argument form is zero_new_blk's.
  const bool new_blk_args = name == "new" && has_blk && !dispatch && (n != 0 || k != 0) && n != 15 &&
                            sh.struct_sites.count({&c.irep, in.pc}) == 0;
  const bool is_new = (name == "new" && !has_blk) || is_compile || new_blk_args;
  // a zero-argument builtin takes no block (mruby's ignores one given), so a block is passed and not used
  // Array#first ignores keyword arguments (mruby passes them to it as none: first(n: 1) is first), so a first with keywords
  // is its zero-argument call once the keywords are evaluated
  const bool first_kw = n == 0 && k != 0 && name == "first";
  // a block decides the result of these (max, min, sort, uniq, count; chars and bytes yield), so a call with one is not
  // the zero-argument builtin: it is lowered by its block form below, or refused
  const bool blk_matters = name == "max" || name == "min" || name == "minmax" || name == "sort" || name == "uniq" || name == "count" ||
                           name == "chars" || name == "bytes" || name == "each_index" || name == "split" || name == "uniq!" || name == "sum";
  const bool zero = n == 0 && (k == 0 || first_kw) && zero_arg_method(name, code) && (!blk_matters || !has_blk);
  const bool binary = !has_blk && n == 1 && k == 0 && binary_method(name, op);
  const bool append = !has_blk && n == 1 && k == 0 && name == "<<";
  // push / append of one or more arguments (mrbbc_push pushes each in turn, so the array is the receiver of each push)
  const bool push = !has_blk && k == 0 && n >= 1 && n <= 14 && (name == "push" || name == "append");
  // include and extend of modules on the receiver (mrbbc_include; a splat too): the value is the receiver
  const bool include_call = !has_blk && k == 0 && n >= 1 && (name == "include" || name == "extend");
  int which = 0;
  const bool reflect = !has_blk && n == 1 && k == 0 && reflection_method(name, which);
  // the one-argument String (and Array) builtins (mrbbc_str_one)
  const bool str1 = !has_blk && n == 1 && k == 0 && str1_method(name, which);
  // start_with? and end_with? take any number of prefix arguments (none: false), passed as an argument vector
  const bool str_any = !has_blk && k == 0 && (name == "start_with?" || name == "end_with?");
  // squeeze and squeeze! of any number of character sets (mrbbc_str_squeeze), and codepoints (mrbbc_str_codepoints)
  const bool str_squeeze = !has_blk && k == 0 && n != 15 && (name == "squeeze" || name == "squeeze!");
  const bool str_codepoints = !has_blk && k == 0 && n == 0 && name == "codepoints";
  const bool str_grapheme_clusters = !has_blk && k == 0 && n == 0 && name == "grapheme_clusters";
  // chomp and chomp! take zero or one argument, chop and chop! none (mrbbc_str_chomp, by its code)
  const bool str_chomp = !has_blk && k == 0 && str_chomp_method(name, which) &&
                         (which == kStrChomp || which == kStrChompBang ? n <= 1 : n == 0);
  // strip, lstrip, rstrip and their bang forms, and the case mappings downcase, upcase, capitalize, swapcase and their
  // bang forms (mrbbc_str_mut, by its code)
  const bool str_mut = !has_blk && n == 0 && k == 0 && str_mut_method(name, which);
  // the case mappings with option arguments (downcase(:turkic), upcase(:ascii), ...; any count, so that CRuby's "too many
  // options" is raised at run time): mrbbc_str_case_opts, with the receiver and the options in an argument vector
  const bool str_case_opt = !has_blk && k == 0 && n >= 1 && n != 15 && str_mut_method(name, which) && which >= kStrDowncase;
  // byteslice, index and rindex take one or two arguments (mrbbc_str_idx, by its code)
  const bool str_idx = !has_blk && (n == 1 || n == 2) && k == 0 && str_idx_method(name, which);
  // center, ljust and rjust take the width and an optional pad String (mrbbc_str_justify, by its code)
  const bool str_just = !has_blk && (n == 1 || n == 2) && k == 0 && str_just_method(name, which);
  // scrub interprets UTF-8 bytes, with the default replacement or one explicit String/nil replacement
  const bool str_scrub = !has_blk && k == 0 && n <= 1 && name == "scrub";
  // scrub! is scrub in place (mrbbc_str_scrub_bang)
  const bool str_scrub_bang = !has_blk && k == 0 && n <= 1 && name == "scrub!";
  // encode and encode! with 0 or 2 positional arguments, or with keyword options (invalid:, undef:) (mrbbc_str_encode2 / mrbbc_str_encode_opts)
  const bool encode_kw = !has_blk && ((n == 1 && k != 0 && k != 15) || ((n == 0 || n == 2) && k != 15)) &&
                         (name == "encode" || name == "encode!");
  // merge with keyword pairs and no positional argument (h.merge("k" => v)): the pairs form the other Hash (mrbbc_hash_merge)
  const bool merge_kw = !has_blk && n == 0 && k != 0 && name == "merge";
  // setbyte takes the index and the value (mrbbc_str_setbyte)
  const bool str_setbyte = !has_blk && n == 2 && k == 0 && name == "setbyte";
  // method_defined? and const_defined? (one or two arguments for the latter) of a class or module (mrbbc_mod_query)
  const bool mod_query = !has_blk && k == 0 && mod_query_method(name, which) &&
                         (n == 1 || (n == 2 && name == "const_defined?"));
  // tap takes no arguments (a block is required at run time, but the call lowers without one too); then/yield_self and
  // loop take no arguments and require the block (mrbbc_tap, mrbbc_then, mrbbc_loop)
  const bool tap = n == 0 && k == 0 && name == "tap";
  // the methods of CRuby's uri library (uri_method, mrbbc_uri_send) in a program that reads URI; encode_www_form of
  // `key: value` pairs takes them as its Hash, as CRuby does
  const bool uri = sh.uses_uri && !has_blk &&
                   ((k == 0 && uri_method(name, n)) || (n == 0 && k != 0 && name == "encode_www_form"));
  const bool instance_eval_block = has_blk && n == 0 && k == 0 && name == "instance_eval";
  const bool then_yield = has_blk && n == 0 && k == 0 && (name == "then" || name == "yield_self");
  const bool loop = has_blk && n == 0 && k == 0 && name == "loop";
  // respond_to?(name, include_all): CRuby's answer, which counts a private or protected method only with include_all
  // (mruby 4.0's counts them either way; mrbbc_respond_to)
  const bool reflect2 = !has_blk && n == 2 && k == 0 && name == "respond_to?";
  int rx_which = 0;
  const bool regex = !has_blk && n == 1 && k == 0 && regex_method(name, rx_which);
  // sub and gsub with a String replacement, scan with a pattern, and split with a pattern and optional limit.
  const bool pattern_str = !has_blk && k == 0 &&
      ((n == 2 && (name == "sub" || name == "gsub")) || (n == 1 && name == "scan") ||
       ((n == 1 || n == 2) && name == "split"));
  int acc_which = 0;
  unsigned acc_lo = 0, acc_hi = 0;
  // the Hash and Array accessor builtins (mrbbc_acc_fn): a block form of fetch and delete would run it, so those refuse
  // one; a block given to [] is ignored, as mruby's does
  const bool acc_fn = k == 0 && acc_method(name, acc_which, acc_lo, acc_hi) && n >= acc_lo && n <= acc_hi &&
                      (!has_blk || acc_which == kASlice);
  // join with a separator (mrbbc_join; a block is ignored, as mruby's does): the separator in R[a+1]
  const bool join_sep = k == 0 && n == 1 && name == "join";
  const bool round = !has_blk && k == 0 && (n == 0 || n == 1) && name == "round";
  // round(half: mode) and round(digits, half: mode): the keyword and its value are R[a+n+1] and R[a+n+2] (mrbbc_round_half)
  const bool round_half = !has_blk && k == 1 && (n == 0 || n == 1) && name == "round";
  const bool iterate = has_blk && n == 0 && k == 0 && (name == "map" || name == "collect" || name == "find" || name == "each" || name == "reject" || name == "map!" || name == "filter" ||
                          name == "group_by" || name == "transform_values" || name == "to_h" || name == "all?" || name == "take_while" || name == "each_key" || name == "each_value" || name == "each_index" || name == "reject!" || name == "transform_values!" ||
                          name == "flat_map" || name == "filter_map" || name == "select" || name == "each_byte" || name == "each_char" ||
                          name == "any?" || name == "detect" || name == "find_all" || name == "transform_keys" ||
                          name == "drop_while" || name == "slice_when" || name == "chunk");
  // each_with_object, find and detect take one object (n == 1) and pass/call it (mrbbc_iter2)
  const bool iterate2 = has_blk && k == 0 && n == 1 && (name == "each_with_object" || name == "find" || name == "detect");
  // reverse_each and each_with_index of an Array take a block and return the receiver (mrbbc_reverse_each, mrbbc_each_with_index)
  const bool reverse_each = has_blk && n == 0 && k == 0 && name == "reverse_each";
  // with_index(offset) and each_with_index with a block that a blockless map, each, select, ... was fused into (its kind;
  // -1 for any other call): mrbbc_with_index
  int wi_kind = -1;
  if (has_blk && k == 0 && ((name == "with_index" && n <= 1) || (name == "each_with_index" && n == 0))) {
    const auto wi = sh.with_index_sites.find({&c.irep, in.pc});
    if (wi != sh.with_index_sites.end()) wi_kind = wi->second;
  }
  const bool each_with_index = has_blk && n == 0 && k == 0 && name == "each_with_index" && wi_kind < 0;
  // key? of a Hash with its key (mrbbc_hash_has_key)
  const bool has_key = !has_blk && n == 1 && k == 0 && name == "key?";
  // Zero-argument new with a block dispatches by class at runtime.
  const bool zero_new_blk = has_blk && n == 0 && k == 0 && name == "new";
  // Fiber#resume(args), Fiber#transfer(args), Fiber.yield(args) and Fiber#alive? (mrbbc_fiber_resume, mrbbc_fiber_transfer,
  // mrbbc_fiber_yield, mrbbc_fiber_alive): the runtime raises NoMethodError for another receiver. Fiber is a builtin
  // constant, so Fiber.yield is not a send on an unknown constant (unknown_const_recv). Fiber.current is the zero-argument
  // builtin current (kMCurrent, as Thread.current).
  const bool fiber_resume = !has_blk && k == 0 && n <= 14 && name == "resume";
  const bool fiber_transfer = !has_blk && k == 0 && n <= 14 && name == "transfer";
  const bool fiber_yield = !has_blk && k == 0 && n <= 14 && name == "yield";
  const bool fiber_alive = !has_blk && k == 0 && n == 0 && name == "alive?";
  // Array#max and Array#index with a block (mrbbc_ary_max_blk, mrbbc_ary_index_blk): the block is called per element
  const bool ary_max_blk = has_blk && n == 0 && k == 0 && name == "max";
  const bool ary_index_blk = has_blk && n == 0 && k == 0 && name == "index";
  // find_index with a block, of an Array, a Hash or a Range (mrbbc_find_index_blk)
  const bool find_index_blk = has_blk && n == 0 && k == 0 && name == "find_index" && !dispatch;
  // String#each_line([sep][, chomp: bool]) { |line| } and IO#each_line (mrbbc_each_line): the keyword pair, when there is
  // one, is R[a+n+1] and R[a+n+2]
  const bool each_line = has_blk && n <= 1 && k <= 1 && name == "each_line" && !dispatch;
  // Hash#delete(key) with a block (mrbbc_hash_delete_blk): the removed value, or the block's value for a missing key
  const bool hash_delete_blk = has_blk && n == 1 && k == 0 && name == "delete" && !dispatch;
  // Array.new(size) with a closed block: each element is the block's value for its index (mrbbc_array_new_blk)
  const bool array_new_blk = has_blk && n == 1 && k == 0 && name == "new" && closed_blk;
  // to_h of an Array of [key, value] pairs (or a Hash, which is its own to_h), and a blockless each_with_index, which is
  // the array of [element, index] pairs here (mrbbc_ary_to_h, mrbbc_ary_each_with_index); see the runtime for the limit
  const bool to_h_pairs = !has_blk && n == 0 && k == 0 && name == "to_h";
  const bool enum_pairs = !has_blk && n == 0 && k == 0 &&
      (name == "each_with_index" || (name == "with_index" && sh.char_index_sites.count({&c.irep, in.pc}) != 0));
  // any? without a block: a truthy element of an Array, or a non-empty Hash (mrbbc_any)
  const bool any_plain = !has_blk && n == 0 && k == 0 && name == "any?";
  // call (and .()) with positional arguments, or a splat of them (`callable.call(*values)`, n 15: emit_call_args spreads the
  // Array), on a block or lambda value: mrbbc_blk_call yields it (a program's own call is dispatched)
  // (when the program defines call too, this runs in the branch for a receiver none of its classes answers: a block value)
  const bool blk_call = !has_blk && k == 0 && name == "call" && n <= 15;
  // Hash#fetch(key) { |key| ... } (the block when the key is missing) and Hash#fetch(key, default)
  const bool fetch_blk = has_blk && n == 1 && k == 0 && name == "fetch";
  // Integer#upto(limit) and downto(limit) with a block: the block gets each integer in turn (mrbbc_int_step)
  const bool int_step = has_blk && n == 1 && k == 0 && (name == "upto" || name == "downto");
  const bool fetch_dflt = !has_blk && n == 2 && k == 0 && name == "fetch";
  // [x].pack(fmt), str.unpack(fmt) and str.unpack1(fmt) for the directives mrbbc_pack and mrbbc_unpack* handle
  const bool pack_one = !has_blk && n == 1 && k == 0 && (name == "pack" || name == "unpack" || name == "unpack1") && !dispatch;
  // concat(other) of one argument on an Array or a String (mrbbc_concat)
  const bool concat_one = !has_blk && n == 1 && k == 0 && name == "concat" && !dispatch;
  // Integer#times { |i| ... } (mrbbc_int_times)
  const bool int_times = has_blk && n == 0 && k == 0 && name == "times" && !dispatch;
  // Float#finite?, nan? and infinite? with no argument (mrbbc_flt_pred)
  const int flt_pred = (n == 0 && k == 0 && !has_blk && !dispatch) ? (name == "finite?" ? 0 : name == "nan?" ? 1 : name == "infinite?" ? 2 : -1) : -1;
  // Array#sort_by { |x| ... } (mrbbc_ary_sort_by_blk)
  const bool sort_by_blk = has_blk && n == 0 && k == 0 && name == "sort_by" && !dispatch;
  // Integer#divmod(other) (mrbbc_divmod): the floored quotient and remainder as a pair
  const bool divmod_one = !has_blk && n == 1 && k == 0 && name == "divmod" && !dispatch;
  // String#to_i(base), count(obj), Array#take(n), Array#delete_at(index) and replace(other), any?(pattern), none?(pattern),
  // all?(pattern), Integer#div(other), Array#pop(n) and Encoding.find(name) (mrbbc_send1_more); with a program method of
  // the name (dispatch), the builtin of a receiver that has none (String#count beside Prism's CodeUnitsCache#count)
  const int send1_more = (!has_blk && n == 1 && k == 0)
      ? (name == "to_i" ? kS1ToI : name == "count" ? kS1Count : name == "take" ? kS1Take : name == "delete_at" ? kS1DeleteAt :
         name == "replace" ? kS1Replace : name == "clock_gettime" ? kS1ClockGettime :
         name == "slice!" ? kS1SliceBang : name == "cover?" ? kS1Cover : name == "each_slice" ? kS1EachSlice :
         name == "each_cons" ? kS1EachCons : name == "default=" ? kS1HashDefaultEq : name == "default_proc=" ? kS1HashDefaultProcEq :
         name == "begin" ? kS1MatchBegin : name == "end" ? kS1MatchEnd : name == "offset" ? kS1MatchOffset :
         name == "any?" ? kS1AnyP : name == "none?" ? kS1NoneP : name == "all?" ? kS1AllP : name == "div" ? kS1Div :
         name == "pop" ? kS1PopN : name == "find" ? kS1Find : -1) : -1;
  // count, none?, delete_if, sort, sort! and inject and reduce with a block, each_cons(n) and Integer#step(limit[, step])
  // (mrbbc_blk_misc)
  // sub, gsub, sub!, gsub! and scan of a pattern with a block (each match yielded, $~ set) and zip(*others) with a block
  // grep and grep_v with a block, fill with a block (no argument, a start, a start and a length, or a Range), and uniq and
  // uniq! with a block, partition, sort_by!, max_by and min_by with a block, and Hash#each_pair (mrbbc_blk_misc)
  const bool zip_fallback = name == "zip";
  const int blk_misc = (has_blk && k == 0 && (!dispatch || zip_fallback))
      ? (n == 0 && name == "count" ? kBCount : n == 0 && name == "none?" ? kBNone : n == 0 && name == "delete_if" ? kBDeleteIf :
         n == 0 && name == "sort" ? kBSort : n == 0 && name == "sort!" ? kBSortBang : n <= 1 && name == "inject" ? kBInject :
         n <= 1 && name == "reduce" ? kBReduce :
         n == 1 && name == "each_cons" ? kBEachCons : (n == 1 || n == 2) && name == "step" ? kBStep :
         n == 1 && name == "sub" ? kBSub : n == 1 && name == "gsub" ? kBGsub : n == 1 && name == "sub!" ? kBSubBang :
         n == 1 && name == "gsub!" ? kBGsubBang : n == 1 && name == "scan" ? kBScan : n <= 14 && name == "zip" ? kBZip :
         n == 1 && name == "each_slice" ? kBEachSlice : n == 1 && name == "grep" ? kBGrep :
         n == 1 && name == "grep_v" ? kBGrepV : n <= 2 && name == "fill" ? kBFill : n == 0 && name == "uniq" ? kBUniq :
         n == 0 && name == "uniq!" ? kBUniqBang : n == 0 && name == "partition" ? kBPartition :
         n == 0 && name == "sort_by!" ? kBSortByBang : n == 0 && name == "max_by" ? kBMaxBy : n == 0 && name == "min_by" ? kBMinBy :
         n == 0 && name == "each_pair" ? kBEachPair : n == 0 && name == "sum" ? kBSum : -1)
      // Integer#step also when the program defines a step of its own (optcarrot's NES#step): an Integer receiver has no
      // program method, so the dispatch falls through to it
      : (has_blk && k == 0 && (n == 1 || n == 2) && name == "step") ? kBStep : -1;
  // slice!, rotate and rotate!, unshift and prepend (a splat too), tr, tr!, tr_s and tr_s!, zip and transpose, File.extname
  // and File.basename, sub! and gsub! with a String replacement, grep and grep_v, fill, and Complex.polar and Complex.rect
  // (rectangular), dig, Array#at, Hash#except, slice (a Hash's keys, or an Array's or a String's []), values_at, !~,
  // has_key? and member?, flatten! and compact!, intersect?, one? and all? without a block, to_hash, lines and ceil
  // (mrbbc_send_more)
  const int send_more = (!has_blk && k == 0 && (!dispatch || zip_fallback))
      ? ((n == 1 || n == 2) && name == "slice!" ? kXSliceBang : n <= 1 && name == "rotate" ? kXRotate :
         n <= 1 && name == "rotate!" ? kXRotateBang :
         (name == "unshift" || name == "prepend") ? (n == 15 ? kXUnshiftSplat : kXUnshift) :
         n == 2 && name == "tr" ? kXTr : n == 2 && name == "tr!" ? kXTrBang : n == 2 && name == "tr_s" ? kXTrS :
         n == 2 && name == "tr_s!" ? kXTrSBang : n <= 14 && name == "zip" ? kXZip : n == 0 && name == "transpose" ? kXTranspose :
         n == 1 && name == "extname" ? kXExtname : n == 1 && name == "basename" ? kXBasename :
         n == 2 && name == "sub!" ? kXSubBang : n == 2 && name == "gsub!" ? kXGsubBang :
         n == 1 && name == "grep" ? kXGrep : n == 1 && name == "grep_v" ? kXGrepV : n >= 1 && n <= 3 && name == "fill" ? kXFill :
         n >= 1 && n <= 2 && name == "polar" ? kXCpxPolar :
         n >= 1 && n <= 2 && (name == "rect" || name == "rectangular") ? kXCpxRect :
         (n == 1 || n == 2) && name == "step" ? kXStep : (n == 1 || n == 2) && name == "inject" ? kXInject :
         (n == 1 || n == 2) && name == "reduce" ? kXReduce :
         n >= 1 && name == "dig" ? kXDig : n == 1 && name == "at" ? kXAt : name == "except" ? kXExcept :
         name == "slice" ? kXSlice : name == "values_at" ? kXValuesAt :
         n == 1 && name == "!~" ? kXNotMatch : n == 1 && name == "has_key?" ? kXHasKey : n == 1 && name == "member?" ? kXMember :
         n == 0 && name == "flatten!" ? kXFlattenBang : n == 0 && name == "compact!" ? kXCompactBang :
         n == 1 && name == "intersect?" ? kXIntersectP : n == 0 && name == "one?" ? kXOneP : n == 0 && name == "all?" ? kXAllP :
         n == 0 && name == "to_hash" ? kXToHash : n == 0 && name == "lines" ? kXLines : n == 0 && name == "ceil" ? kXCeil :
         n != 1 && name == "concat" ? kXConcat : n != 2 && name == "insert" ? kXInsert :
         name == "product" ? kXProduct : -1)
      : (!has_blk && k == 0 && (n == 1 || n == 2) && name == "step") ? kXStep : -1;
  // Exception#backtrace and exception (of no argument or a message), reverse_each without a block, clamp(min, max) and
  // clamp(range), truncate(digits), and select!, keep_if and filter! with a block (mrbbc_core_more); a block given to the
  // blockless ones is ignored, as mruby's do
  const int core_more = (k == 0 && !dispatch)
      ? (!has_blk && n == 0 && name == "backtrace" ? kCmBacktrace : !has_blk && n <= 1 && name == "exception" ? kCmException :
         !has_blk && n == 0 && name == "reverse_each" ? kCmReverseEach :
         !has_blk && (n == 1 || n == 2) && name == "clamp" ? kCmClamp : !has_blk && n == 1 && name == "truncate" ? kCmTruncate :
         has_blk && n == 0 && name == "select!" ? kCmSelectBang : has_blk && n == 0 && name == "keep_if" ? kCmKeepIf :
         has_blk && n == 0 && name == "filter!" ? kCmFilterBang : -1)
      : -1;
  // Exception#cause, set_backtrace, backtrace_locations and full_message, a Location's lineno and labels, the class variable
  // reflection, const_set, remove_instance_variable and instance_methods, and lazy and a Lazy's force
  // (mrbbc_core_extra)
  int core_extra = (k == 0 && !dispatch && !has_blk) ? core_extra_method(name, n) : -1;
  // Regexp.union and Regexp.escape only where the receiver is the constant Regexp (regexp_class_sites)
  if ((core_extra == kCxRegexpUnion || core_extra == kCxRegexpEscape) && sh.regexp_class_sites.count({&c.irep, in.pc}) == 0)
    core_extra = -1;
  // rand of a Random (or the Random class, or Kernel), Random.srand, Random#seed, and shuffle, shuffle! and sample with an
  // optional random: keyword (mrbbc_random)
  const int random_fn = (!dispatch && !has_blk && (k == 0 || k == 1))
      ? (k == 0 && n <= 1 && name == "rand" ? kRndRand : k == 0 && n <= 1 && name == "srand" ? kRndSrand :
         k == 0 && n == 0 && name == "seed" ? kRndSeed : n == 0 && name == "shuffle" ? kRndShuffle :
         n == 0 && name == "shuffle!" ? kRndShuffleBang : n <= 1 && name == "sample" ? kRndSample : -1)
      : -1;
  // the methods of Set, Mutex and Monitor, to_set and eql? (mrbbc_set_send, by name)
  const bool set_send = set_send_method(name, n, k, has_blk);
  // Hash#merge! with keyword pairs and no positional argument (h.merge!(a: 1)): the pairs form the other Hash, as merge's
  const bool merge_bang_kw = !has_blk && n == 0 && k != 0 && name == "merge!";
  // Float#floor and Integer#floor with no argument (mrbbc_floor)
  const bool floor_plain = !has_blk && n == 0 && k == 0 && name == "floor" && !dispatch;
  // Integer#to_s(base) (mrbbc_int_to_s_base): the digits of an Integer in base 2 to 36
  const bool int_to_s_base = !has_blk && n == 1 && k == 0 && name == "to_s";
  // Array#first(n): a new Array of the first n elements (mrbbc_ary_first)
  const bool first_n = !has_blk && n == 1 && k == 0 && name == "first";
  // Hash#key(value): the first key whose value is == value, else nil (mrbbc_hash_key_of)
  const bool key_of = !has_blk && n == 1 && k == 0 && name == "key" && !dispatch;
  // Array#insert(index, value): the value goes before index (a negative index counts from the end, after the last
  // element; an index past the end pads with nil) (mrbbc_ary_insert)
  const bool ary_insert = !has_blk && n == 2 && k == 0 && name == "insert" && !dispatch;
  // Array#[]=(start, length, value) (mrbbc_ary_splice; also the fallback of a program's own []=, which takes two)
  const bool ary_splice = !has_blk && n == 3 && k == 0 && name == "[]=";
  // class_eval, module_eval and instance_eval of a String (mrbbc_eval_string): a closed world has no eval, so the call raises
  // NotImplementedError when it runs (a program's paths that never run it, as Discourse's profiler patches, still compile)
  // Math.sqrt(x), log2(x) and the other one-argument functions of Math (mrbbc_math1, which checks the receiver is Math)
  const bool math1 = !has_blk && n == 1 && k == 0 && !dispatch &&
      (name == "sqrt" || name == "cbrt" || name == "exp" || name == "log" || name == "log2" || name == "log10" || name == "sin" ||
       name == "cos" || name == "tan" || name == "asin" || name == "acos" || name == "atan" || name == "sinh" || name == "cosh" ||
       name == "tanh");
  const bool eval_string = !has_blk && n == 1 && k == 0 && !dispatch &&
      (name == "class_eval" || name == "module_eval" || name == "instance_eval");
  // Hash#merge!(other) and its alias update: the pairs of other are set into the receiver (existing keys keep their place)
  // (mrbbc_hash_merge_bang, mrbbc_hash_update)
  const bool hash_merge = !has_blk && n == 1 && k == 0 && (name == "merge!" || name == "merge" || name == "update") && !dispatch;
  // each_char without a block: the array of one-byte Strings (the approximation of the Enumerator, as each_with_index is)
  const bool chars_plain = !has_blk && n == 0 && k == 0 && name == "each_char";
  const bool lines_plain = !has_blk && n == 0 && k == 0 && name == "each_line";
  // Integer#times without a block: the Array 0...receiver (mrbbc_int_times_ary), where the times check at the SEND0 has
  // found the next call one that gives the Enumerator's result on that Array
  const bool times_plain = !has_blk && n == 0 && k == 0 && name == "times" && !dispatch;
  // Comparable#between?(lo, hi): lo <= self <= hi with the comparison operators (mrbbc_between)
  const bool between = !has_blk && n == 2 && k == 0 && name == "between?" && !dispatch;
  // Time's methods (mrbbc_time_send; time_method), when no other builtin above takes the call
  const bool time_send = !has_blk && time_method(name, n, k);
  // the child process calls (mrbbc_process_send): a Process::Status's queries on any receiver (a NoMethodError at run time
  // for another one), and on the constant Process (host_const_name) pid, last_status, wait, waitpid, wait2 and spawn, on
  // Open3 capture2, capture2e and capture3 (keywords are their options)
  const bool proc_send = !has_blk && mode == SendMode::kDirect &&
      ((n == 0 && k == 0 &&
        (name == "success?" || name == "exitstatus" || name == "exited?" || name == "signaled?" || name == "termsig" ||
         name == "stopped?" || name == "stopsig" || name == "coredump?" || name == "pid")) ||
       (sh.host_const_recv == "Process" &&
        ((name == "last_status" && n == 0 && k == 0) || ((name == "wait" || name == "waitpid" || name == "wait2") && n <= 2 && k == 0) ||
         (name == "spawn" && n >= 1))) ||
       (sh.host_const_recv == "Open3" && (name == "capture2" || name == "capture2e" || name == "capture3") && n >= 1));
  // File::Stat's mtime, atime, file?, directory? and symlink? (mrbbc_stat_send), of a name the program does not define; a
  // File::Stat's size and ctime are String#size's and Time#ctime's calls, which answer it too
  const bool stat_send = !has_blk && n == 0 && k == 0 && !dispatch && !time_send &&
      (name == "mtime" || name == "atime" || name == "file?" || name == "directory?" || name == "symlink?" ||
       name == "dev" || name == "ino" || name == "nlink" || name == "uid" || name == "gid" || name == "mode");
  // eql? of one argument (mrbbc_eql: a Hash key's equality, which a Data's or Struct's members take eql? too); also the
  // fallback of a program's eql? for a receiver of no program eql?
  const bool eql_one = !has_blk && n == 1 && k == 0 && name == "eql?";
  // instance_variable_get, _set and _defined? and const_get, with the name (and value) the call gives
  const bool ivar_get = !has_blk && n == 1 && k == 0 && name == "instance_variable_get";
  const bool ivar_set = !has_blk && n == 2 && k == 0 && name == "instance_variable_set";
  const bool ivar_def = !has_blk && n == 1 && k == 0 && name == "instance_variable_defined?";
  const bool const_get = !has_blk && n == 1 && k == 0 && name == "const_get";
  // File.open of one to three arguments (mrbbc_file_open): a reading block gets an IO of the file's content, a writing one
  // (a "w" or "a" mode, or open(2) flags) an IO of the open file; without a block the IO is the value
  const bool file_open = k == 0 && n >= 1 && n <= 3 && name == "open";
  // recv.method(name) (mrbbc_method_new), and Method#arity, owner, receiver and to_proc (mrbbc_method_query)
  const bool method_new = !has_blk && n == 1 && k == 0 && name == "method";
  // [] of no argument or of three or more: no Array, Hash or String builtin takes these, a Proc or a Method does (mrbbc_aref_any)
  const bool aref_any = !has_blk && k == 0 && name == "[]" && (n == 0 || (n >= 3 && n <= 14));
  const int method_query = (!has_blk && n == 0 && k == 0)
      ? (name == "owner" ? 1 : name == "receiver" ? 2 : name == "to_proc" ? 3 : -1) : -1;
  // Proc#arity, parameters and lambda?, and Method#arity and parameters (mrbbc_proc_query, from the program's parameter
  // lists: param_shapes_data)
  const int proc_query = (!has_blk && n == 0 && k == 0)
      ? (name == "arity" ? 0 : name == "parameters" ? 1 : name == "lambda?" ? 2 : -1) : -1;
  // the host's objects (mrbbc_host_send): File, Dir and IO's class methods, and the standard streams' write, print, puts
  // and flush (a splat of arguments too: `@io.write(*args)`), an IO's close, closed? and rewind, and an open File's
  // flock, fsync, fileno, chmod and readline; a stream's << is mrbbc_append's
  const bool host = !has_blk && k == 0 &&
      ((name == "read" && n <= 1) || (name == "write" && n >= 1) || (name == "binread" && n == 1) ||
       (name == "binwrite" && n == 2) ||
       (n == 1 && (name == "exist?" || name == "file?" || name == "directory?" || name == "executable?" || name == "readable?")) ||
       name == "puts" || name == "print" || (name == "flush" && n == 0) || (name == "binmode" && n == 0) ||
       (name == "sync=" && n == 1) || (n == 0 && (name == "close" || name == "closed?" || name == "rewind")) ||
       // an open File's flock(op), fsync, fileno, stat, lstat and chmod(mode), and readline of a File.open's IO (not Kernel#readline)
       (name == "flock" && n == 1) || (n == 0 && (name == "fsync" || name == "fileno" || name == "stat" || name == "lstat")) || (name == "chmod" && n == 1) ||
       (name == "readline" && n == 0 && mode != SendMode::kSelf));
  // a builtin of one class at a count outside its arity (String's bytesize, Array's pop, ...): mrbbc_arity_fail raises the
  // ArgumentError for the receiver's class, and NoMethodError for any other receiver (the name has no other builtin)
  if (!dispatch && !has_blk && k == 0 && n != 15 && builtin_arity_out(name, n) && !uri) {
    sh.shadow.insert(name);
    c.line("(eval (call void &\"mrbbc_arity_fail\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\" (const long " + num(n) + ")))");
    return;
  }
  if (!dispatch && !is_new && !zero && !binary && !append && !push && !reflect && !reflect2 && !regex &&
      !pattern_str && !acc_fn && !join_sep && !iterate && !iterate2 && !host && !file_open && !round && !round_half && !ivar_get && !ivar_set && !ivar_def &&
      !const_get && !str1 && !str_any && !str_squeeze && !str_codepoints && !str_grapheme_clusters && !str_chomp && !str_mut && !str_case_opt && !str_idx && !str_just && !str_scrub && !str_scrub_bang && !encode_kw && !str_setbyte && !mod_query && !tap &&
      !then_yield && !instance_eval_block && !loop && !reverse_each && !each_with_index && !has_key && !zero_new_blk && !ary_max_blk && !ary_index_blk && !find_index_blk && !each_line && !hash_delete_blk && !array_new_blk && !to_h_pairs && !enum_pairs && !any_plain && !blk_call && !fetch_blk && !fetch_dflt && !pack_one && !first_n && !key_of && !ary_insert && !ary_splice && !eval_string && !math1 && !hash_merge && !merge_kw && !between && !eql_one && !chars_plain && !lines_plain && !times_plain && !int_step && !int_to_s_base && !floor_plain && !divmod_one && !sort_by_blk && flt_pred < 0 && !int_times && !concat_one &&
      send1_more < 0 && blk_misc < 0 && core_more < 0 && core_extra < 0 && random_fn < 0 && !merge_bang_kw && !method_new && method_query < 0 && proc_query < 0 && !aref_any && send_more < 0 &&
      !fiber_resume && !fiber_transfer && !fiber_yield && !fiber_alive && !include_call && wi_kind < 0 && !time_send && !stat_send && !proc_send && !uri && !set_send)
  {
    if (sh.unknown_const_recv == in.pc && !g_module_mode) {
      // the receiver's GETCONST raised NameError already, unless the runtime has the constant: then it refuses at run time
      c.line("(eval (call void &\"mrbbc_send_unknown_const\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\"))");
      if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
      return;
    }
    // a name the program defines nowhere, that a run-time accessor may answer (attr_* of names known at run time): the
    // receiver's lookup (mrbbc_find_send) finds the accessor, and with none the call is a NoMethodError
    // a module: another module's or a native method, looked up at run time (emit_native_call), else NoMethodError
    if (g_module_mode) native = true;
    else if (!dyn_attr_call(sh, name, n, k, has_blk) && !method_missing_call(sh, k, has_blk))
      refuse(has_blk ? "with a block is not lowered yet" : "is not lowered yet");
    dispatch = true;
  }
  // a builtin call of a name the program does not define never looks at the program's methods: no run-time accessor may
  // take that name (mrbbc_attr_dyn)
  if (!dispatch) sh.shadow.insert(name);
  if (!dispatch && !is_new && k != 0 && !first_kw && !encode_kw && !merge_kw && !merge_bang_kw && !round_half && !each_line && random_fn < 0 && !time_send && !proc_send && !uri) refuse("with keyword arguments is not lowered yet");
  // dig, except, slice, values_at, concat, insert and product take a splat's elements as their arguments (mrbbc_send_more's negative count)
  const bool splat_more = send_more == kXDig || send_more == kXExcept || send_more == kXSlice || send_more == kXValuesAt ||
                          send_more == kXConcat || send_more == kXInsert || send_more == kXProduct;
  // (the child process calls take a splat's elements as their arguments, its keyword hash as their options)
  if (!dispatch && n == 15 && send_more != kXUnshiftSplat && !splat_more && !is_new && !include_call && !proc_send && !str_any)
    refuse("with a splat of arguments is not lowered yet");
  if (!dispatch && !is_new && n == 15 && k != 0 && !proc_send) refuse("with a splat and keyword arguments is not lowered yet");

  const std::string pc = std::to_string(in.pc) + sfx;
  // the block of the call is after the arguments and the keyword pairs
  const unsigned blk_reg = block_reg(a, n, k);
  const bool shared_fc = dispatch && g_shared_dispatch && g_no_ic;
  const bool fc_const_ak = n != 15 && k != 15;
  std::string sd_id, sd_argv, sd_blk, sd_argc, sd_kw;
  std::ostringstream saved_body;
  if (dispatch) {
    const CallArgs ca = emit_call_args(c, "argv" + pc, c.reg(a), a, n, k);
    const std::string id = c.fresh();
    const std::string blk = (shared_fc && !has_blk && fc_const_ak) ? "" : (has_blk ? c.reg(blk_reg) : nil_block(c, "nil" + pc));
    if (shared_fc) {
      sh.user_call_kw = true;
      sh.find_and_call = true;
      sd_id = id;
      sd_argv = ca.argv;
      sd_blk = blk;
      sd_argc = ca.argc;
      sd_kw = ca.kw;
      std::swap(c.body, saved_body);
    } else {
      if (g_no_ic) {
        if (mode == SendMode::kSend || mode == SendMode::kSelf) {
          c.line("(let " + id + " int (call int &\"mrbbc_find_any\" " + c.reg(a) + " @\"" +
                 symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
        } else {
          c.line("(let " + id + " int (call int &\"mrbbc_find_send_self\" " + c.reg(0) + " " + c.reg(a) + " @\"" +
                 symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
        }
      } else {
        // the finder (mrbbc_find_ic): 2 is mrbbc_find_any (send and self calls), 1 mrbbc_find_send
        // an explicit receiver's lookup also takes the caller's self (R0), which a protected method is checked against
        if (mode == SendMode::kSend || mode == SendMode::kSelf) {
          emit_find_ic(c, id, c.reg(a), "@\"" + symbol_data(sh, name) + "\"", ca.argc, ca.kw, send_ic(sh));
        } else {
          c.line("(let " + id + " int (call int &\"mrbbc_find_ic_self\" " + c.reg(0) + " " + c.reg(a) + " @\"" +
                 symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + " " + send_ic(sh) + "))");
        }
      }
      esc_send_hook(c, id, name, a, n);
      stk_send_hook(c, id, name, a, n, ca.argv);
      const VargsCall *va = std::exchange(c.vcall, nullptr);
      c.vcall_taken = va != nullptr;
      const bool shared_handled = emit_method_branches(c, sh, name, id, c.reg(a), ca.argv, blk, ca.argc, ca.kw, nullptr, "", va);
      // a native method's id is not a program method's: the hook runs it (it ignores the program's ids, as the branches above do)
      if ((native || file_io_read(name) || g_module_mode) && !shared_handled) emit_native_call(c, id, c.reg(a), ca.argv, blk, ca.argc, ca.kw, k);
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else {
        emit_unwind_check(c);
      }
      const std::string neg = c.fresh();
      c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
      c.line("(if " + neg + " (then");
    }
  }
  if (is_new && !(new_blk_args && array_new_blk)) {
    if (is_compile) c.line("(eval (call void &\"mrbbc_regexp_compile_check\" " + c.reg(a) + "))");
    const auto site = sh.struct_sites.find({&c.irep, in.pc});
    if (site != sh.struct_sites.end() && !has_blk && k == 0 && site->second.size() == n) {
      // Struct.new of the literal members: the class, then each member's reader and writer (mrbbc_struct_member)
      c.line("(eval (call void &\"mrbbc_struct_new\" " + c.reg(a) + "))");
      for (const auto &m : site->second) {
        c.line("(eval (call void &\"mrbbc_struct_member\" " + c.reg(a) + " @\"" + symbol_data(sh, std::get<0>(m)) +
               "\" @\"" + symbol_data(sh, std::get<0>(m) + "=") + "\" @\"" + symbol_data(sh, "@" + std::get<0>(m)) +
               "\" (const long " + num(std::get<1>(m)) + ") (const long " + num(std::get<2>(m)) + ")))");
      }
    } else {
      emit_new(c, sh, a, n, k, pc, has_blk ? c.reg(block_reg(a, n, k)) : "");
    }
  } else if (include_call) {
    const CallArgs ca = emit_call_args(c, "incargv" + pc, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_include\" " + c.reg(a) + " " + c.reg(a) + " " + ca.argv + " " + ca.argc + " (const int " +
           num(name == "include" ? 0 : 1) + ")))");
  } else if (zero) {
    // Array#size and length inline (emit_ary_size); with a program's method of the name (dispatch), this is the branch
    // its lookup did not find one in, so the receiver's is the builtin
    std::string done;
    if ((code == kMSize || code == kMLength) && ary_index_inline()) {
      done = done_label(c);
      emit_ary_size(c, c.reg(a), c.reg(a), done);
    }
    c.line("(eval (call void &\"mrbbc_send0\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(code) + ")))");
    if (!done.empty()) c.line("(label " + done + ")");
    if (code == kMJoin) emit_unwind_check(c);
  } else if (method_new) {
    c.line("(eval (call void &\"mrbbc_method_new\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (aref_any) {
    const CallArgs ca = emit_call_args(c, "aargv" + pc, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_aref_any\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
    emit_unwind_check(c);
  } else if (method_query >= 0) {
    c.line("(eval (call void &\"mrbbc_method_query\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(method_query) + ")))");
  } else if (proc_query >= 0) {
    sh.param_shapes = true;
    c.line("(eval (call void &\"mrbbc_proc_query\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(proc_query) +
           ") @\"mrbbc_blk_shapes\" @\"mrbbc_meth_shapes\"))");
  } else if (join_sep) {
    // Array#join with the separator in R[a+1] (mrbbc_join): a block is passed and not used, as mruby's ignores one
    // given. The element to_s calls may run the program, so the unwind check follows it, as the zero-argument join's
    c.line("(eval (call void &\"mrbbc_join\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
    emit_unwind_check(c);
  } else if (append) {
    c.line("(eval (call void &\"mrbbc_append\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (push) {
    for (unsigned i = 1; i <= n; ++i) c.line("(eval (call void &\"mrbbc_push\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + i) + "))");
  } else if (reflect && name == "respond_to?") {
    // respond_to?(name) of R[a] (mrbbc_respond_to: CRuby's answer, false for a private or protected method)
    c.line("(eval (call void &\"mrbbc_respond_to\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a) +
           " (const long 1)))");
    emit_unwind_check(c);
  } else if (reflect) {
    // the reflection of R[a] with R[a+1] (is_a? and kind_of? take a class or module; respond_to? a name): it may run the
    // program's to_s for an error message, so the unwind check follows it
    c.line("(eval (call void &\"mrbbc_reflect\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(which) + ")))");
    emit_unwind_check(c);
  } else if (reflect2) {
    // respond_to?(name, include_all) of R[a] (mrbbc_respond_to)
    c.line("(eval (call void &\"mrbbc_respond_to\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) +
           " (const long 2)))");
    emit_unwind_check(c);
  } else if (str1) {
    // a one-argument String (or Array) builtin of R[a] with R[a+1] (mrbbc_str_one); no program code runs in these
    c.line("(eval (call void &\"mrbbc_str_one\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(which) + ")))");
  } else if (str_any && n == 15) {
    // start_with?(*prefixes) and end_with?(*suffixes): the splat's Array R[a+1] holds the prefixes (mrbbc_str_any_splat)
    c.line("(eval (call void &\"mrbbc_str_any_splat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(name == "start_with?" ? 0 : 1) + ")))");
  } else if (str_squeeze) {
    // squeeze and squeeze! of R[a] with the sets R[a+1..a+n], in a vector of their own, self first (as start_with?'s)
    const CallArgs ca = emit_call_args(c, "sqzargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_str_squeeze\" " + c.reg(a) + " " + ca.argv + " (const long " + num(n + 1) +
           ") (const int " + num(name == "squeeze!" ? 1 : 0) + ")))");
  } else if (str_codepoints) {
    c.line("(eval (call void &\"mrbbc_str_codepoints\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (str_grapheme_clusters) {
    c.line("(eval (call void &\"mrbbc_str_grapheme_clusters\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (str_any) {
    // start_with? and end_with? of R[a] with any number of prefixes: the arguments go in a vector of their own, self
    // first (as a call's does); the count is the vector's (self and the prefixes). Each prefix must be a String (a
    // TypeError for any other, in order, as mruby converts them).
    const CallArgs ca = emit_call_args(c, "strargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_str_any\" " + c.reg(a) + " " + ca.argv + " (const long " + num(n + 1) +
           ") (const int " + num(name == "start_with?" ? 0 : 1) + ")))");
  } else if (str_chomp) {
    // chomp, chomp!, chop and chop! of R[a] (the argument, when given, is R[a+1]; R[a] stands in without one, as round's
    // digits do). No program code runs in these.
    c.line("(eval (call void &\"mrbbc_str_chomp\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) +
           " (const long " + num(n) + ") (const int " + num(which) + ")))");
  } else if (str_mut) {
    // strip, lstrip, rstrip and the case mappings of R[a], and their bang forms, which mutate the receiver in place
    c.line("(eval (call void &\"mrbbc_str_mut\" " + c.reg(a) + " " + c.reg(a) + " (const int " + num(which) + ")))");
  } else if (str_case_opt) {
    // a case mapping of R[a] with its options R[a+1..a+n] (a vector, the receiver first, as start_with?'s)
    const CallArgs ca = emit_call_args(c, "caseargv" + std::to_string(in.pc) + sfx, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_str_case_opts\" " + c.reg(a) + " " + ca.argv + " (const long " + num(n + 1) +
           ") (const int " + num(which) + ")))");
  } else if (str_idx) {
    // byteslice, index and rindex of R[a] (one or two arguments; the second is R[a] itself when absent, as round's is)
    c.line("(eval (call void &\"mrbbc_str_idx\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
           num(n) + ") " + c.reg(n == 2 ? a + 2 : a) + " (const int " + num(which) + ")))");
    emit_unwind_check(c);
  } else if (str_just) {
    // center, ljust and rjust of R[a] with the width R[a+1] and the pad R[a+2] (R[a] stands in when absent, as byteslice's does)
    c.line("(eval (call void &\"mrbbc_str_justify\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
           num(n) + ") " + c.reg(n == 2 ? a + 2 : a) + " (const int " + num(which) + ")))");
    emit_unwind_check(c);
  } else if (str_scrub) {
    c.line("(eval (call void &\"mrbbc_str_scrub\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) +
           " (const long " + num(n) + ")))");
  } else if (str_scrub_bang) {
    c.line("(eval (call void &\"mrbbc_str_scrub_bang\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) +
           " (const long " + num(n) + ")))");
    emit_unwind_check(c);
  } else if (merge_kw && k == 15) {
    // merge(**h): R[a+1] is already the keyword Hash (built by HASH and HASHCAT), so it is the other Hash
    c.line("(eval (call void &\"mrbbc_hash_merge\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (merge_bang_kw) {
    // merge!(**pairs) of R[a]: the other Hash is R[a+1] (k 15), or built from the k keyword pairs at R[a+1] in a slot of its
    // own, as merge's (mrbbc_hash_merge_bang)
    std::string other = c.reg(a + 1);
    if (k != 15) {
      other = "$\"mrgbkw" + std::to_string(c.pc) + "\"";
      c.add_slot("mrgbkw" + std::to_string(c.pc), kV());
      c.line("(eval (call void &\"mrbbc_hash_new\" " + other + " (const long " + num(k) + ")))");
      for (unsigned i = 0; i < k; ++i) {
        c.line("(eval (call void &\"mrbbc_hash_set\" " + other + " " + c.reg(a + 1 + 2 * i) + " " +
               c.reg(a + 1 + 2 * i + 1) + "))");
      }
    }
    c.line("(eval (call void &\"mrbbc_hash_merge_bang\" " + c.reg(a) + " " + c.reg(a) + " " + other + "))");
  } else if (merge_kw) {
    // merge(**pairs) of R[a] with the k keyword pairs at R[a+1]: the other Hash is built in a slot of its own
    const std::string h = "mrgkw" + std::to_string(c.pc);
    c.add_slot(h, kV());
    c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
    for (unsigned i = 0; i < k; ++i) {
      c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + 1 + 2 * i) + " " +
             c.reg(a + 1 + 2 * i + 1) + "))");
    }
    c.line("(eval (call void &\"mrbbc_hash_merge\" " + c.reg(a) + " " + c.reg(a) + " $\"" + h + "\"))");
  } else if (encode_kw) {
    // encode([to[, from]], **opts) and encode!([to[, from]], **opts)
    std::string opts_arg;
    if (k > 0) {
      const std::string h = "encopts" + std::to_string(c.pc);
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
      for (unsigned i = 0; i < k; ++i) {
        c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + n + 1 + 2 * i) + " " +
               c.reg(a + n + 1 + 2 * i + 1) + "))");
      }
      opts_arg = "$\"" + h + "\"";
    } else {
      opts_arg = nil_block(c, "encoptnil" + std::to_string(c.pc));
    }
    if (n == 1) {
      c.line("(eval (call void &\"mrbbc_str_encode_opts\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
             opts_arg + " (const int " + num(name == "encode!" ? 1 : 0) + ")))");
    } else {
      const std::string nilv = nil_block(c, "encnil" + std::to_string(c.pc));
      const std::string to_r = n >= 1 ? c.reg(a + 1) : nilv;
      const std::string from_r = n >= 2 ? c.reg(a + 2) : nilv;
      c.line("(eval (call void &\"mrbbc_str_encode2\" " + c.reg(a) + " " + c.reg(a) + " " + to_r + " " + from_r + " " +
             opts_arg + " (const int " + num(name == "encode!" ? 1 : 0) + ")))");
    }
    emit_unwind_check(c);
  } else if (str_setbyte) {
    // setbyte writes R[a+2] into R[a] at R[a+1] and gives the written byte
    c.line("(eval (call void &\"mrbbc_str_setbyte\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(a + 2) + "))");
  } else if (mod_query) {
    // method_defined? and const_defined? of the class or module R[a], with the name R[a+1] (and the inherit flag R[a+2]
    // for const_defined? with two arguments; R[a] itself stands in without one, as round's digits do)
    c.line("(eval (call void &\"mrbbc_mod_query\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
           num(n) + ") " + c.reg(n == 2 ? a + 2 : a) + " (const int " + num(which) + ")))");
  } else if (tap) {
    // tap yields R[a] to its block and gives R[a] (without a block it is LocalJumpError, as a yield without one is)
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "tapnil" + pc);
    c.line("(eval (call void &\"mrbbc_tap\" " + c.reg(a) + " " + c.reg(a) + " " + blk + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (instance_eval_block) {
    c.line("(eval (call void &\"mrbbc_instance_eval\" " + c.reg(a) + " " + c.reg(a) + " " +
           c.reg(block_reg(a, n, k)) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (then_yield) {
    // then and yield_self give the block's value for R[a]
    c.line("(eval (call void &\"mrbbc_then\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(block_reg(a, n, k)) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (loop) {
    // loop yields forever; a break takes its value, any other pending exit passes through
    c.line("(eval (call void &\"mrbbc_loop\" " + c.reg(a) + " " + c.reg(block_reg(a, n, k)) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (regex) {
    // =~, ===, match? and match of R[a] with R[a+1] (mrbbc_regex_send). === of a program object runs its ==, so the unwind
    // check follows it, as the reflection's does
    c.line("(eval (call void &\"mrbbc_regex_send\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(rx_which) + ")))");
    emit_unwind_check(c);
  } else if (acc_fn) {
    // the Hash or Array accessor of R[a] with R[a+1..R[a+n] (mrbbc_acc_fn): fetch, delete and the two-argument [];
    // No program code runs in these, so no unwind check
    c.line("(eval (call void &\"mrbbc_acc_fn\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) +
           " (const long " + num(n) + ") (const int " + num(acc_which) + ")))");
  } else if (pattern_str) {
    // the receiver is a String: the replacement and the pattern are R[a+2] and R[a+1]; no program code runs in these
    if (name == "scan") {
      c.line("(eval (call void &\"mrbbc_str_scan\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
    } else if (name == "split") {
      if (n == 2) {
        c.line("(eval (call void &\"mrbbc_str_split_limit\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) +
               " " + c.reg(a + 2) + "))");
      } else {
        c.line("(eval (call void &\"mrbbc_str_split\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
      }
    } else {
      c.line("(eval (call void &\"mrbbc_str_sub\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) +
             " (const int " + num(name == "gsub" ? 1 : 0) + ")))");
    }
  } else if (wi_kind >= 0) {
    // recv.map.with_index(offset) { |x, i| } and the other fused forms: the offset is R[a+1] (nil when there is none)
    const std::string off = n == 1 ? c.reg(a + 1) : nil_block(c, "wioff" + pc);
    c.line("(eval (call void &\"mrbbc_with_index\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + " " + off +
           " (const int " + num(wi_kind) + ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (iterate) {
    const int method = (name == "map" || name == "collect") ? 0 : name == "find" ? 1 : name == "each" ? 2 : name == "reject" ? 3 : name == "map!" ? 4 :
                       name == "filter" ? 5 : name == "flat_map" ? 6 : name == "filter_map" ? 7 : name == "each_byte" ? 8 : name == "each_char" ? 10 : name == "any?" ? 12 :
                       name == "group_by" ? 13 : name == "transform_values" ? 14 : name == "to_h" ? 15 : name == "all?" ? 16 : name == "take_while" ? 17 : name == "each_key" ? 18 : name == "each_value" ? 19 : name == "each_index" ? 20 : name == "reject!" ? 21 : name == "transform_values!" ? 22 :
                       name == "detect" ? 23 : name == "find_all" ? 24 : name == "transform_keys" ? 25 : name == "drop_while" ? 26 :
                       name == "slice_when" ? 27 : name == "chunk" ? 28 : 11;
    c.line("(eval (call void &\"mrbbc_iter\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) +
           " (const int " + num(method) + ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (iterate2) {
    // each_with_object passes its argument (R[a+1]) with each element; find/detect calls R[a+1].call when none matched
    const int method = name == "each_with_object" ? 9 : 1;
    c.line("(eval (call void &\"mrbbc_iter2\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + " " + c.reg(a + 1) +
           " (const int " + num(method) + ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (reverse_each || each_with_index) {
    c.line("(eval (call void &\"" + std::string(reverse_each ? "mrbbc_reverse_each" : "mrbbc_each_with_index") + "\" " +
           c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (has_key) {
    c.line("(eval (call void &\"mrbbc_hash_has_key\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (to_h_pairs) {
    c.line("(eval (call void &\"mrbbc_ary_to_h\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (send1_more >= 0) {
    c.line("(eval (call void &\"mrbbc_send1_more\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const int " +
           num(send1_more) + ")))");
    emit_unwind_check(c);
  } else if (send_more >= 0) {
    // the arguments are R[a+1] .. R[a+n] (a pointer to the first; with none, R[a], not read); a splat's Array is R[a+1]
    const long nargs = send_more == kXUnshiftSplat ? 1 : n == 15 ? -1 : static_cast<long>(n);
    if (name == "prepend") {
      // a class's or module's prepend, or Array#prepend (mrbbc_send_prepend; a splat's Array is its one argument, count -1)
      c.line("(eval (call void &\"mrbbc_send_prepend\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
             num(send_more == kXUnshiftSplat ? -1 : nargs) + ")))");
    } else {
      c.line("(eval (call void &\"mrbbc_send_more\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(nargs ? a + 1 : a) +
             " (const long " + num(nargs) + ") (const int " + num(send_more) + ")))");
    }
    // inject(:sym) may call the program's operator method, and dig and values_at a Hash's default proc
    if (send_more == kXInject || send_more == kXReduce || send_more == kXDig || send_more == kXValuesAt) emit_unwind_check(c);
  } else if (random_fn >= 0) {
    // the arguments are R[a+1] .. R[a+n]; the random: pair the two registers after them (nil for none); no program code runs
    const std::string none = nil_block(c, "rndnil" + pc);
    c.line("(eval (call void &\"mrbbc_random\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) + " (const long " +
           num(n) + ") " + (k ? c.reg(a + n + 1) : none) + " " + (k ? c.reg(a + n + 2) : none) + " (const int " +
           num(random_fn) + ")))");
  } else if (core_extra >= 0) {
    // the arguments are R[a+1] .. R[a+n] (R[a] with none, not read); no program code runs
    c.line("(eval (call void &\"mrbbc_core_extra\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a) + " " + c.reg(n ? a + 1 : a) +
           " (const long " + num(n) + ") (const int " + num(core_extra) + ")))");
  } else if (core_more >= 0) {
    // the arguments are R[a+1] .. R[a+n] (a pointer to the first; with none, R[a], not read); the block, when the call has
    // one, is after them
    const std::string blk = has_blk ? c.reg(blk_reg) : nil_block(c, "cmnil" + pc);
    c.line("(eval (call void &\"mrbbc_core_more\" " + c.reg(a) + " " + c.reg(a) + " " + blk + " " + c.reg(n ? a + 1 : a) +
           " (const long " + num(n) + ") (const int " + num(core_more) + ")))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    // exception(message) clones the receiver, which runs the program's initialize_copy when it defines one
    else if (core_more == kCmException) emit_unwind_check(c);
  } else if (set_send) {
    // the receiver and the arguments in a vector, the block (or nil), and the name (mrbbc_set_send)
    const CallArgs ca = emit_call_args(c, "setargv" + pc, c.reg(a), a, n, 0);
    const std::string blk = has_blk ? c.reg(blk_reg) : nil_block(c, "setnil" + pc);
    c.line("(eval (call void &\"mrbbc_set_send\" " + c.reg(a) + " " + ca.argv + " (const long " + num(n) + ") " + blk +
           " @\"" + symbol_data(sh, name) + "\"))");
    // a program's eql? and hash may run (Set membership), and synchronize yields
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
    else emit_unwind_check(c);
  } else if (blk_misc >= 0) {
    // the arguments are R[a+1] .. R[a+n] (a pointer to the first; with none, R[a], not read)
    c.line("(eval (call void &\"mrbbc_blk_misc\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + " " +
           c.reg(n ? a + 1 : a) + " (const long " + num(n) + ") (const int " + num(blk_misc) + ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (find_index_blk) {
    c.line("(eval (call void &\"mrbbc_find_index_blk\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (each_line) {
    // the separator is R[a+1] when given, the keyword pair R[a+n+1] and R[a+n+2] (R[a] when absent: not read)
    c.line("(eval (call void &\"mrbbc_each_line\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + " " +
           c.reg(n ? a + 1 : a) + " (const long " + num(n) + ") " + c.reg(k ? a + n + 1 : a) + " (const long " + num(k) +
           ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (concat_one) {
    c.line("(eval (call void &\"mrbbc_concat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (int_times) {
    c.line("(eval (call void &\"mrbbc_int_times\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (int_step) {
    c.line("(eval (call void &\"mrbbc_int_step\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(blk_reg) +
           " (const int " + std::string(name == "upto" ? "1" : "0") + ")))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (fetch_blk) {
    c.line("(eval (call void &\"mrbbc_hash_fetch_blk\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (chars_plain) {
    c.line("(eval (call void &\"mrbbc_str_chars\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (lines_plain) {
    c.line("(eval (call void &\"mrbbc_str_lines\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (times_plain) {
    c.line("(eval (call void &\"mrbbc_int_times_ary\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (eql_one) {
    c.line("(eval (call void &\"mrbbc_eql\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (between) {
    c.line("(eval (call void &\"mrbbc_between\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) + "))");
  } else if (hash_merge) {
    c.line("(eval (call void &\"" + std::string(name == "merge" ? "mrbbc_hash_merge" : name == "update" ? "mrbbc_hash_update" : "mrbbc_hash_merge_bang") + "\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (math1) {
    c.line("(eval (call void &\"mrbbc_math1\" " + c.reg(a) + " " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\" " + c.reg(a + 1) + "))");
  } else if (eval_string) {
    c.line("(eval (call void &\"mrbbc_eval_string\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\" " + c.reg(a + 1) + "))");
  } else if (ary_splice) {
    c.line("(eval (call void &\"mrbbc_ary_splice\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) + " " +
           c.reg(a + 3) + "))");
  } else if (ary_insert) {
    c.line("(eval (call void &\"mrbbc_ary_insert\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) + "))");
  } else if (key_of) {
    c.line("(eval (call void &\"mrbbc_hash_key_of\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (divmod_one) {
    c.line("(eval (call void &\"mrbbc_divmod\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (flt_pred >= 0) {
    c.line("(eval (call void &\"mrbbc_flt_pred\" " + c.reg(a) + " " + c.reg(a) + " (const int " + std::to_string(flt_pred) + ")))");
  } else if (floor_plain) {
    c.line("(eval (call void &\"mrbbc_floor\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (int_to_s_base) {
    c.line("(eval (call void &\"mrbbc_int_to_s_base\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (first_n) {
    c.line("(eval (call void &\"mrbbc_ary_first\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (pack_one) {
    c.line("(eval (call void &\"" + std::string(name == "pack" ? "mrbbc_pack" : name == "unpack" ? "mrbbc_unpack" : "mrbbc_unpack1") + "\" " + c.reg(a) + " " +
           c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (fetch_dflt) {
    c.line("(eval (call void &\"mrbbc_hash_fetch_dflt\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(a + 2) + "))");
  } else if (blk_call) {
    const CallArgs ca = emit_call_args(c, "bargv" + pc, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_blk_call\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + "))");
  } else if (any_plain) {
    c.line("(eval (call void &\"mrbbc_any\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (enum_pairs) {
    c.line("(eval (call void &\"mrbbc_ary_each_with_index\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (array_new_blk) {
    c.line("(eval (call void &\"mrbbc_array_new_blk\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (hash_delete_blk) {
    c.line("(eval (call void &\"mrbbc_hash_delete_blk\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(blk_reg) + "))");
    emit_unwind_check(c);
  } else if (ary_max_blk || ary_index_blk || sort_by_blk) {
    c.line("(eval (call void &\"" + std::string(ary_max_blk ? "mrbbc_ary_max_blk" : sort_by_blk ? "mrbbc_ary_sort_by_blk" : "mrbbc_ary_index_blk") + "\" " +
           c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + "))");
    emit_unwind_check(c);
  } else if (zero_new_blk) {
    c.line("(eval (call void &\"mrbbc_new_blk\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(blk_reg) + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if (fiber_resume || fiber_transfer || fiber_yield) {
    // the switch runs the program on another stack and comes back here: no pending return or break crosses it
    const CallArgs ca = emit_call_args(c, "fargv" + pc, c.reg(a), a, n, k);
    c.line(std::string("(eval (call void &\"") +
           (fiber_resume ? "mrbbc_fiber_resume" : fiber_transfer ? "mrbbc_fiber_transfer" : "mrbbc_fiber_yield") + "\" " + c.reg(a) + " " +
           ca.argv + " " + ca.argc + "))");
  } else if (fiber_alive) {
    c.line("(eval (call void &\"mrbbc_fiber_alive\" " + c.reg(a) + " " + c.reg(a) + "))");
  } else if (file_open) {
    // without a block no program code runs: the IO is the value (or the runtime raises)
    const std::string blk = has_blk ? c.reg(blk_reg) : nil_block(c, "fonil" + pc);
    c.line("(eval (call void &\"mrbbc_file_open\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " +
           num(n) + ") " + blk + "))");
    if (has_blk) emit_block_site(c, c.reg(a), in.pc + in.len);
  } else if ((host || (mode == SendMode::kSelf && !has_blk && k == 0 && n <= 14)) && mode == SendMode::kSelf &&
             (name == "puts" || name == "print" || name == "warn")) {
    // a self call of puts, print or warn that no program method of self answers (the program defines the name on another
    // class: a $stdout wrapper's puts or a logger's warn) is Kernel's, as the self call of a name the program does not define is
    const CallArgs ca = emit_call_args(c, "kargv" + pc, c.reg(a), a, n, 0);
    const char *fn = name == "puts" ? "mrbbc_puts" : name == "print" ? "mrbbc_kernel_print" : "mrbbc_kernel_warn";
    c.line("(eval (call void &\"" + std::string(fn) + "\" " + ca.argv + " " + ca.argc + "))");
    emit_unwind_check(c);
    store_tag(c, c.reg(a), kTagNil);
  } else if (uri) {
    // encode_www_form's to_s of a key or a value may be the program's: the unwind check follows. Its keyword pairs are its
    // Hash, built in a slot (as merge's) and passed as the one argument (R[a+1], the first pair's key, is free then)
    if (k != 0) {
      if (k != 15) {
        const std::string h = "urikw" + pc;
        c.add_slot(h, kV());
        c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
        for (unsigned i = 0; i < k; ++i) {
          c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + 1 + 2 * i) + " " +
                 c.reg(a + 1 + 2 * i + 1) + "))");
        }
        c.line("(copy " + vsize() + " " + c.reg(a + 1) + " $\"" + h + "\")");
      }
    }
    const CallArgs ca = emit_call_args(c, "uargv" + pc, c.reg(a), a, k != 0 ? 1 : n, 0);
    c.line("(eval (call void &\"mrbbc_uri_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" + symbol_data(sh, name) + "\"))");
    emit_unwind_check(c);
  } else if (host) {
    // a stream's to_s of an argument may be the program's: the unwind check follows
    const CallArgs ca = emit_call_args(c, "hargv" + pc, c.reg(a), a, n, 0);
    c.line("(eval (call void &\"mrbbc_host_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " @\"" + symbol_data(sh, name) + "\"))");
    emit_unwind_check(c);
  } else if (ivar_get || ivar_set || ivar_def) {
    // the instance variable named by R[a+1] of R[a]; the value of a set is R[a+2]. No program code runs, so no unwind check.
    const int which = ivar_get ? kIvarGet : ivar_set ? kIvarSet : kIvarDefined;
    c.line("(eval (call void &\"mrbbc_ivar_dyn\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " +
           c.reg(ivar_set ? a + 2 : a + 1) + " (const int " + num(which) + ")))");
  } else if (const_get) {
    c.line("(eval (call void &\"mrbbc_const_get\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + "))");
  } else if (binary) {
    emit_binop_fast(c, op, c.reg(a), c.reg(a), c.reg(a + 1));
  } else if (round_half) {
    c.line("(eval (call void &\"mrbbc_round_half\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
           c.reg(n ? a + 1 : a) + " " + c.reg(a + n + 1) + " " + c.reg(a + n + 2) + "))");
  } else if (round) {
    // the digits are R[a+1] when given; a call with none passes R[a] (not read)
    c.line("(eval (call void &\"mrbbc_round\" " + c.reg(a) + " " + c.reg(a) + " (const long " + num(n) + ") " +
           c.reg(n ? a + 1 : a) + "))");
  } else if (proc_send) {
    // the child process call of the name (mrbbc_process_send), the keyword hash after the arguments; no program code runs
    const CallArgs ca = emit_call_args(c, "procargv" + pc, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_process_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + " @\"" +
           symbol_data(sh, name) + "\"))");
  } else if (stat_send) {
    // File::Stat's method of the name (mrbbc_stat_send)
    c.line("(eval (call void &\"mrbbc_stat_send\" " + c.reg(a) + " " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\"))");
  } else if (time_send) {
    // Time's method of the name (mrbbc_time_send), the keyword hash after the arguments
    const CallArgs ca = emit_call_args(c, "timeargv" + pc, c.reg(a), a, n, k);
    c.line("(eval (call void &\"mrbbc_time_send\" " + c.reg(a) + " " + ca.argv + " " + ca.argc + " " + ca.kw + " @\"" +
           symbol_data(sh, name) + "\"))");
  } else if (dispatch && method_missing_call(sh, k, has_blk) && mode != SendMode::kPublic) {
    // no method of the name: the receiver's method_missing(:name, *args) (mrbbc_method_missing), NoMethodError without one
    const CallArgs ca = emit_call_args(c, "mmargv" + pc, c.reg(a), a, n, 0);
    const std::string blk = nil_block(c, "mmnil" + pc);
    c.line("(eval (call void &\"mrbbc_method_missing\" " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " @\"" +
           symbol_data(sh, name) + "\"))");
    emit_unwind_check(c);
  } else if (mode == SendMode::kDirect || mode == SendMode::kSelf) {
    c.line("(eval (call void &\"mrbbc_no_method\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\"))");
  } else {
    // a send's name no method answers: NoMethodError (public_send: a top-level def is private), or a refusal for a builtin
    c.line("(eval (call void &\"mrbbc_send_fail\" " + c.reg(a) + " @\"" + symbol_data(sh, name) + "\" (const int " +
           num(mode == SendMode::kPublic ? 1 : 0) + ")))");
  }
  if (shared_fc) {
    const std::string fb = c.body.str();
    std::swap(c.body, saved_body);
    int finder = (mode == SendMode::kSend || mode == SendMode::kSelf) ? 0 : 1;
    int fail_kind = 0;
    if (fb.find("mrbbc_no_method") != std::string::npos && fb.find('\n') == fb.size() - 1) {
      fail_kind = 2;
    } else if (fb.find("mrbbc_send_fail") != std::string::npos && fb.find('\n') == fb.size() - 1) {
      fail_kind = (mode == SendMode::kPublic) ? 6 : 4;
    }
    const int f_arg = finder | fail_kind;
    std::string call;
    bool nb_unwind = false;
    if (fc_const_ak) {
      const int kw_v = k == 0 ? 0 : 1;
      const int meta = f_arg | (kw_v << 4) | (static_cast<int>(n) << 6);
      if (!has_blk) {
        sh.find_and_call_nb = true;
        // NB_UNWIND: a site whose failure the runtime raises takes the unwind flag as the result (mrbbc_find_and_call_nb)
        // instead of a call of mrbbc_unwinding after it. NB_SEND0: a fallback that is one builtin of the receiver into
        // itself (mrbbc_send0 R R m) is run by mrbbc_find_and_call_nb too, m in the meta.
        const std::string s0 = "  (eval (call void &\"mrbbc_send0\" " + c.reg(a) + " " + c.reg(a) + " (const int ";
        long send0 = -1;
        if (fail_kind == 0 && fb.compare(0, s0.size(), s0) == 0 && fb.find('\n') == fb.size() - 1 &&
            fb.compare(fb.size() - 4, 4, ")))\n") == 0) {
          const std::string digits = fb.substr(s0.size(), fb.size() - 4 - s0.size());
          if (!digits.empty() && digits.size() <= 3 && digits.find_first_not_of("0123456789") == std::string::npos)
            send0 = std::stol(digits);
        }
        nb_unwind = (fail_kind != 0 || send0 >= 0) && !(c.kind == Kind::Main && !c.sh.top_return);
        if (!nb_unwind) send0 = -1;
        const long m = meta | (nb_unwind ? 1L << 10 : 0) | (send0 >= 0 ? (1L << 11) | (send0 << 12) : 0);
        call = "(call int &\"mrbbc_find_and_call_nb\" (const long " + std::to_string(m) + ") " +
               c.reg(0) + " " +
               c.reg(a) + " " + sd_argv + " @\"" + symbol_data(sh, name) + "\")";
      } else {
        sh.find_and_call_blk = true;
        call = "(call int &\"mrbbc_find_and_call_blk\" (const long " + std::to_string(meta) + ") " + c.reg(0) + " " +
               c.reg(a) + " " + sd_argv + " " + sd_blk + " @\"" + symbol_data(sh, name) + "\")";
      }
    } else {
      call = "(call int &\"mrbbc_find_and_call\" (const long " + std::to_string(f_arg) + ") " + c.reg(0) + " " +
             c.reg(a) + " " + sd_argv + " " + sd_blk + " @\"" + symbol_data(sh, name) + "\" " + sd_argc + " " + sd_kw + ")";
    }
    if (nb_unwind) {
      const std::string r = c.fresh(), p = c.fresh();
      c.line("(let " + r + " int " + call + ")");
      c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
      emit_unwind_exit(c, p);
    } else if (fail_kind != 0) {
      c.line("(eval " + call + ")");
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else {
        emit_unwind_check(c);
      }
    } else {
      c.line("(let " + sd_id + " int " + call + ")");
      if (has_blk) {
        emit_block_site(c, c.reg(a), in.pc + in.len);
      } else {
        emit_unwind_check(c);
      }
      const std::string neg = c.fresh();
      c.line("(let " + neg + " bool (lt.s int " + sd_id + " (const int 0)))");
      c.line("(if " + neg + " (then");
      c.body << fb;
      c.line("))");
    }
  } else if (dispatch) {
    c.line("))");
  }
}

// R[a] = R[a].send(R[a+1], R[a+2] .. R[a+n]) (send, __send__ and public_send: mode), the name first. A literal name (a
// LOADSYM or a STRING before the call) is lowered as the call of that method (lower_send, after drop_name). Any other name is
// looked up at run time among the receiver's program methods (mrbbc_find_dyn: send's lookup, or public_send's), and the method
// found is called through the program's dispatcher (mrbbc_user_call), so a site costs one lookup and one call, not a test of
// each name the program defines. With no program method, the name is tested against each builtin lower_send runs for the
// arity: the first that is the name runs its call, and no name at all is a NoMethodError (mrbbc_send_fail_dyn), or a refusal
// for a builtin name the lowering does not run. Dynamic block calls dispatch program/native methods; keywords are refused.
// A send of the family with keyword arguments (k pairs after the arguments, or a `**h` splat, k = 15): a literal name is the
// method's own call, with the arguments, the keywords and the block moved down over the name; a name known at run time (the
// first argument, or the first element of a splat of arguments, mrbbc_splat_argv_name) is the receiver's program method of
// the name (mrbbc_find_dyn: send's or public_send's lookup), called with the keyword flag (the module's mrbbc_user_call_kw).
// No builtin is tried for such a name: mrbbc_send_fail_dyn raises NotImplementedError for a builtin's name, else
// NoMethodError.
void lower_send_family_kw(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                          std::size_t idx, SendMode mode, unsigned a, unsigned n, unsigned k, bool has_blk) {
  const std::string pub = num(mode == SendMode::kPublic ? 1 : 0);
  const unsigned kregs = k == 15 ? 1 : 2 * k;
  std::string literal;
  if (n != 15 && literal_name(irep, insns, idx, a + 1, literal) && (sh.defined.count(literal) != 0 || !sh.dyn_names || mruby_builtin_name(literal))) {
    for (unsigned r = a + 2; r <= a + n + kregs + (has_blk ? 1 : 0); ++r)
      c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
    lower_send(c, sh, in, literal, a, n - 1, k, has_blk, mode);
    return;
  }
  const std::string slot = c.uniq();
  c.add_slot(slot, kV());
  CallArgs ca;
  std::string blk;
  if (n == 15) {
    // R[a+1] is the Array [name, args...]; the keywords follow it (a hash of their pairs, or the `**h` hash itself)
    std::string kw = c.reg(a + 2);
    if (k != 15) {
      const std::string h = slot + "_kw";
      c.add_slot(h, kV());
      c.line("(eval (call void &\"mrbbc_hash_new\" $\"" + h + "\" (const long " + num(k) + ")))");
      for (unsigned i = 0; i < k; ++i)
        c.line("(eval (call void &\"mrbbc_hash_set\" $\"" + h + "\" " + c.reg(a + 2 + 2 * i) + " " + c.reg(a + 3 + 2 * i) + "))");
      kw = "$\"" + h + "\"";
    }
    ca.kw = kw_flag(c, k, a + 2);
    if (k == 15) {
      // The splatted-name send drops an empty keyword hash before calling the target.
      const std::string empty = c.fresh();
      c.line("(let " + empty + " bool (eq long " + ca.kw + " (const long 2)))");
      c.line("(if " + empty + " (then (set " + ca.kw + " (const long 0))))");
    }
    ca.argv = c.fresh();
    c.line("(let " + ca.argv + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_splat_argv_name\" $\"" + slot + "\" " +
           c.reg(a) + " " + c.reg(a + 1) + " " + kw + "))");
    ca.argc = c.fresh();
    c.line("(let " + ca.argc + " long (call long &\"mrbbc_splat_name_argc\" " + c.reg(a + 1) + "))");
    blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "kwnil" + c.uniq());
  } else {
    c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
    for (unsigned r = a + 2; r <= a + n + kregs + (has_blk ? 1 : 0); ++r)
      c.line("(copy " + vsize() + " " + c.reg(r - 1) + " " + c.reg(r) + ")");
    ca = emit_call_args(c, "dynkwargv" + c.uniq(), c.reg(a), a, n - 1, k);
    blk = has_blk ? c.reg(block_reg(a, n - 1, k)) : nil_block(c, "kwnil" + c.uniq());
  }
  const std::string id = c.fresh(), missing = c.fresh();
  c.line("(let " + id + " int (call int &\"mrbbc_find_dyn\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc + " " + ca.kw +
         " (const int " + pub + ")))");
  c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
  c.line("(if " + missing + " (then (eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot +
         "\" (const int " + pub + ")))))");
  c.line("(eval (call void &\"mrbbc_user_call_kw\" " + id + " " + c.reg(a) + " " + ca.argv + " " + blk + " " + ca.argc + " " +
         ca.kw + "))");
  sh.user_call_kw = true;
  if (has_blk) {
    emit_block_site(c, c.reg(a), in.pc + in.len);
  } else {
    emit_unwind_check(c);
  }
}

void lower_send_family(Ctx &c, Shared &sh, const mrb::Insn &in, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                       std::size_t idx, SendMode mode, const std::string &name, unsigned a, unsigned n, unsigned k,
                       bool has_blk) {
  auto refuse = [&](const std::string &why) {
    throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                  std::to_string(in.pc) + ")");
  };
  if (n == 0) refuse("with no name or keyword arguments is not lowered yet");
  if (k != 0) {
    lower_send_family_kw(c, sh, in, irep, insns, idx, mode, a, n, k, has_blk);
    return;
  }
  if (n == 15) {
    // a splat (`send(*a)`, `send(name, *args)`: R[a+1] is the Array [name, args...]): the program method of the name runs with
    // the other elements (mrbbc_send_splat). With none, the builtins of no argument and of one are tried by the name and the
    // count (mrbbc_splat_shift gives both, and the first argument into R[a+1]), as a dynamic name's are; any other name is
    // mrbbc_send_fail_dyn's error.
    const int pub = mode == SendMode::kPublic ? 1 : 0;
    const std::string blk = has_blk ? c.reg(block_reg(a, n, k)) : nil_block(c, "snil" + c.uniq());
    const std::string done = c.fresh(), hit = c.fresh();
    c.line("(let " + done + " int (call int &\"mrbbc_send_splat\" " + c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " " + blk +
           " (const int " + num(pub) + ")))");
    if (has_blk) {
      emit_block_site(c, c.reg(a), in.pc + in.len);
    } else {
      emit_unwind_check(c);
    }
    c.line("(let " + hit + " bool (eq int " + done + " (const int 0)))");
    c.line("(if " + hit + " (then");
    const std::string slot = c.uniq();
    c.add_slot(slot, kV());
    const std::string cnt = c.fresh();
    c.line("(let " + cnt + " long (call long &\"mrbbc_splat_shift\" $\"" + slot + "\" " + c.reg(a + 1) + " " + c.reg(a + 1) + "))");
    std::size_t open = 0;
    if (!has_blk) {
      for (unsigned argc = 0; argc <= 1; ++argc) {
        const std::string is = c.fresh();
        c.line("(let " + is + " bool (eq long " + cnt + " (const long " + num(argc) + ")))");
        c.line("(if " + is + " (then");
        std::size_t inner = 0;
        for (const char *b : {"to_s", "size", "length", "inspect", "class", "frozen?", "freeze", "nil?", "empty?", "first", "last",
                              "==", "!=", "<", "<=", ">", ">=", "+", "-", "*", "/", "<<", "is_a?", "kind_of?", "instance_of?",
                              "respond_to?", "equal?", "include?", "[]", "key?", "fetch", "delete"}) {
          if (!lowered_builtin(b, argc)) continue;
          const std::string t = c.fresh(), h = c.fresh();
          c.line("(let " + t + " int (call int &\"mrbbc_name_is\" $\"" + slot + "\" @\"" + symbol_data(sh, b) + "\"))");
          c.line("(let " + h + " bool (eq int " + t + " (const int 1)))");
          c.line("(if " + h + " (then");
          // the builtin's own path: a program method of the name on this receiver was not found above, so the builtin runs
          lower_send(c, sh, in, b, a, argc, 0, false, mode, c.uniq());
          c.line(") (else");
          ++inner;
        }
        c.line("(eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot + "\" (const int " + num(pub) + ")))");
        for (std::size_t i = 0; i < inner; ++i) c.line("))");
        c.line(") (else");
        ++open;
      }
    }
    c.line("(eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot + "\" (const int " + num(pub) + ")))");
    for (std::size_t i = 0; i < open; ++i) c.line("))");
    c.line("))");
    return;
  }
  std::string literal;
  // (a literal name the program does not define, in a program with a define_method of a name known only at run time, is
  // looked up as a name value is: that define_method may make it)
  if (literal_name(irep, insns, idx, a + 1, literal) && (sh.defined.count(literal) != 0 || !sh.dyn_names || mruby_builtin_name(literal))) {
    emit_gem_guard(c, c.reg(a), literal);
    drop_name(c, a, n, has_blk);
    lower_send(c, sh, in, literal, a, n - 1, 0, has_blk, mode);
    return;
  }
  if (has_blk) {
    const std::string slot = c.uniq();
    c.add_slot(slot, kV());
    c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
    drop_name(c, a, n, true);
    const CallArgs ca = emit_call_args(c, "dynblkargv" + c.uniq(), c.reg(a), a, n - 1, 0);
    const std::string id = c.fresh(), missing = c.fresh();
    const std::string pub = num(mode == SendMode::kPublic ? 1 : 0);
    c.line("(let " + id + " int (call int &\"mrbbc_find_dyn\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc + " " + ca.kw +
           " (const int " + pub + ")))");
    c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
    c.line("(if " + missing + " (then (eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot +
           "\" (const int " + pub + ")))))");
    c.line("(eval (call void &\"mrbbc_user_call\" " + id + " " + c.reg(a) + " " + ca.argv + " " +
           c.reg(block_reg(a, n - 1, 0)) + " " + ca.argc + "))");
    emit_block_site(c, c.reg(a), in.pc + in.len);
    return;
  }
  const std::string slot = c.uniq();
  c.add_slot(slot, kV());
  c.line("(copy " + vsize() + " $\"" + slot + "\" " + c.reg(a + 1) + ")");
  drop_name(c, a, n, false);
  // the program's methods first: the receiver's method of the name, called by its number
  const CallArgs pa = emit_call_args(c, "dynpargv" + c.uniq(), c.reg(a), a, n - 1, 0);
  const std::string pid = c.fresh(), phit = c.fresh();
  c.line("(let " + pid + " int (call int &\"mrbbc_find_dyn\" " + c.reg(a) + " $\"" + slot + "\" " + pa.argc + " " + pa.kw +
         " (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ")))");
  const std::string pnil = nil_block(c, "dynpnil" + c.uniq());
  c.line("(let " + phit + " bool (lt.s int " + pid + " (const int 0)))");
  c.line("(if " + phit + " (then");
  // then the builtins of the arity (each once; a name the program defines too runs its dispatch again, which finds no
  // method of the receiver, and then its builtin)
  std::vector<std::string> cands;
  for (const char *b : {"__to_int", "__svalue", "path", "hash", "to_s", "size", "b", "bytesize", "length", "!", "inspect", "first", "join", "name", "superclass", "class", "frozen?", "freeze", "nil?", "empty?", "to_sym", "intern",
                        "to_i", "ord", "object_id", "pop", "max", "last", "begin", "end", "exclude_end?", "+", "-", "*", "/", "==", "!=", "<", "<=", ">", ">=", "**", "<<", "is_a?", "kind_of?",
                        "respond_to?", "instance_of?", "ancestors", "round", "drop", "new", "tap", "method_defined?", "const_defined?", "include?", "delete_prefix", "delete_suffix", "partition", "rpartition",
                        "casecmp", "casecmp?", "equal?", "getbyte", "start_with?", "end_with?", "chomp", "chomp!", "chop", "chop!",
                        "delete_prefix!", "delete_suffix!", "strip", "lstrip", "rstrip", "strip!", "lstrip!", "rstrip!", "downcase", "upcase", "capitalize",
                        "scrub", "swapcase", "downcase!", "upcase!", "capitalize!", "swapcase!", "byteslice", "index", "rindex", "center", "ljust", "rjust", "setbyte", "fetch", "delete",
                        "[]", "reverse", "key?"}) {
    if (lowered_builtin(b, n - 1)) cands.push_back(b);
  }
  std::size_t open = 0;
  for (const std::string &cand : cands) {
    const std::string t = c.fresh(), hit = c.fresh();
    c.line("(let " + t + " int (call int &\"mrbbc_name_is\" $\"" + slot + "\" @\"" + symbol_data(sh, cand) + "\"))");
    c.line("(let " + hit + " bool (eq int " + t + " (const int 1)))");
    c.line("(if " + hit + " (then");
    lower_send(c, sh, in, cand, a, n - 1, 0, false, mode, c.uniq());
    c.line(") (else");
    ++open;
  }
  // a name none of those is may be a run-time accessor's (attr_* of names known at run time): mrbbc_dyn_attr_find gives its
  // number, the run-time reader's or writer's
  const bool dyn = (n == 1 && sh.dyn_reader >= 0) || (n == 2 && sh.dyn_writer >= 0);
  if (dyn) {
    const CallArgs ca = emit_call_args(c, "dynargv" + c.uniq(), c.reg(a), a, n - 1, 0);
    const std::string id = c.fresh(), hit = c.fresh();
    c.line("(let " + id + " int (call int &\"mrbbc_dyn_attr_find\" " + c.reg(a) + " $\"" + slot + "\" " + ca.argc +
           " (const int " + num(mode == SendMode::kPublic ? 1 : 0) + ")))");
    c.line("(let " + hit + " bool (eq int " + id + " (const int " + num(n == 1 ? sh.dyn_reader : sh.dyn_writer) + ")))");
    c.line("(if " + hit + " (then");
    c.line("(eval (call void &\"mrb_m" + std::to_string(n == 1 ? sh.dyn_reader : sh.dyn_writer) + "\" " + c.reg(a) + " " +
           ca.argv + " " + nil_block(c, "dynnil" + c.uniq()) + " " + ca.argc + " " + ca.kw + "))");
    c.line(") (else");
  }
  c.line("(eval (call void &\"mrbbc_send_fail_dyn\" " + c.reg(a) + " $\"" + slot + "\" (const int " +
         num(mode == SendMode::kPublic ? 1 : 0) + ")))");
  if (dyn) c.line("))");
  for (std::size_t i = 0; i < open; ++i) c.line("))");
  c.line(") (else");
  c.line("(eval (call void &\"mrbbc_user_call\" " + pid + " " + c.reg(a) + " " + pa.argv + " " + pnil + " " + pa.argc + "))");
  emit_unwind_check(c);
  c.line("))");
}

// Whether a self call of name with n arguments is lowered as an explicit call on self (a send of the family, an
// instance variable, const_get or tap builtin, the reflection builtins, or a one-argument or index String builtin); the
// caller copies self into the call's receiver register first.
// Whether a method or block body is lexically in the body of a core class the program reopens (`class Integer ... end` at
// the top level, not a `class << obj` body): its self is a value of that class, whose core methods its self calls reach.
bool core_class_scope(const Shared &sh, const mrb::Irep &irep) {
  static const char *const core[] = {"Array", "FalseClass", "Float", "Hash", "Integer", "NilClass", "Range", "String",
                                     "Symbol", "TrueClass"};
  auto it = sh.lexical.find(&irep);
  if (it == sh.lexical.end()) return false;
  for (const char *name : core) {
    if (it->second == name) return true;
  }
  // a program's subclass of Hash (`class Enum < Hash`): its instances are Hashes (the runtime's Hash of the class)
  for (const mrb::Irep *body : sh.hash_subclass_bodies) {
    auto b = sh.lexical.find(body);
    if (b != sh.lexical.end() && !b->second.empty() && b->second == it->second) return true;
  }
  return false;
}

bool self_builtin(const std::string &name, unsigned n) {
  SendMode mode = SendMode::kDirect;
  if (send_family(name, mode)) return n >= 1;
  if (name == "instance_variable_get" || name == "instance_variable_defined?" || name == "const_get") return n == 1;
  if (name == "instance_variable_set") return n == 2;
  // Exception#message of self, in a program's exception class (JsonApiKit's Tuple::InvalidResult#convert_names); a self
  // that is not an exception raises the NoMethodError at run time
  if (name == "message") return n == 0;
  // the class variable reflection, const_set, remove_instance_variable and instance_methods of self (mrbbc_core_extra)
  const int extra = core_extra_method(name, n);
  if (extra >= kCxCvarGet && extra <= kCxPublicInstanceMethods) return true;
  int which = 0;
  if (str1_method(name, which)) return n == 1;
  if (str_chomp_method(name, which)) return n <= 1;
  if (name == "chop" || name == "chop!") return n == 0;
  if (str_mut_method(name, which)) return n == 0;
  if (str_idx_method(name, which)) return n == 1 || n == 2;
  if (str_just_method(name, which)) return n == 1 || n == 2;
  if (name == "setbyte") return n == 2;
  if (mod_query_method(name, which)) return n == 1 || (n == 2 && name == "const_defined?");
  if (name == "tap") return n == 0;
  // dup, clone, freeze and frozen? of self: the SEND0 builtins (a program object's copy runs its initialize_copy)
  if (name == "dup" || name == "clone" || name == "freeze" || name == "frozen?") return n == 0;
  // MonitorMixin's methods of self (an object of a class that includes it): mon_initialize, synchronize, mon_enter, ...
  if (name == "mon_initialize" || name == "mon_enter" || name == "mon_exit" || name == "mon_locked?" ||
      name == "mon_owned?" || name == "mon_try_enter")
    return n == 0;
  if (name == "synchronize" || name == "mon_synchronize") return n == 0;
  return (name == "start_with?" || name == "end_with?");
}

// A copy of one value, `(copy N DST SRC)` on a line of its own, becomes loads and stores of its words: the emitter makes a
// memmove call of a copy, and a value is one word (two for the 16-byte layout).
std::string expand_copies(Ctx &c, const std::string &body) {
  std::istringstream in(body);
  std::ostringstream out;
  std::string line;
  const std::string head = "  (copy " + vsize() + " ";
  const int words = word_layout() ? 1 : 2;
  const std::string ty = word_layout() ? wty() : i64ty();
  while (std::getline(in, line)) {
    std::size_t sp = line.find(' ', head.size());
    if (line.compare(0, head.size(), head) != 0 || line.empty() || line.back() != ')' || sp == std::string::npos ||
        line.find(' ', sp + 1) != std::string::npos) {
      out << line << "\n";
      continue;
    }
    const std::string dst = line.substr(head.size(), sp - head.size());
    const std::string src = line.substr(sp + 1, line.size() - sp - 2);
    std::vector<std::string> vals;
    for (int k = 0; k < words; ++k) {
      std::string p = c.fresh(), v = c.fresh();
      out << "  (let " << p << " (ptr " << ty << ") (offset " << src << " " << 8 * k << "))\n";
      out << "  (let " << v << " " << ty << " (load " << ty << " " << p << "))\n";
      vals.push_back(v);
    }
    for (int k = 0; k < words; ++k) {
      std::string p = c.fresh();
      out << "  (let " << p << " (ptr " << ty << ") (offset " << dst << " " << 8 * k << "))\n";
      out << "  (store " << ty << " " << p << " " << vals[static_cast<std::size_t>(k)] << ")\n";
    }
  }
  return out.str();
}

// The values of a function's slots (argument vectors, temporaries; every slot holds values).
std::size_t slot_values(const Ctx &c) {
  std::size_t n = 0;
  for (const auto &s : c.slots) n += s.second / kV();
  return n;
}

// The collector's roots (mrbrt.h, mrbbc_gc_enter): the slots of the function are placed in its frame after the registers,
// so the frame is every value the function holds, and the function registers it on entry (the runtime sets it to nil) and
// takes it off before it returns. A use of a slot `$"name"` in the body becomes an address in the frame; every `(return)`
// jumps to the one exit, which calls mrbbc_gc_leave. The register record is the slot "gcf" (kGcFrameBytes).
std::string root_frame(Ctx &c, unsigned frame_regs, const std::string &body, const std::string &region_data = "", bool errors = false, const std::string &saved_error = "rerr") {
  std::map<std::string, std::size_t> where;  // a slot's name, as the body names it ($"name"), and its offset in the frame
  std::size_t off = kV() * frame_regs;
  for (const auto &s : c.slots) {
    where["$\"" + s.first + "\""] = off;
    off += s.second;
  }
  std::ostringstream out;
  // a multi_ret method takes the caller's request first, before anything can raise or call (and clears it)
  if (c.kind == Kind::Method && !c.mret.empty() && region_data.empty()) {
    out << "  (let " << c.mret << " long (call long &\"mrbbc_mret_take\"))\n";
  }
  if ((c.kind == Kind::Method || c.kind == Kind::Block) && !c.fret.empty() && region_data.empty()) {
    out << "  (let " << c.fret << " long (call long &\"mrbbc_fret_take\"))\n";
  }
  if (c.kind == Kind::Method && !c.sret.empty() && region_data.empty()) {
    out << "  (let " << c.sret << " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_sret_take\"))\n";
  }
  // so does a method whose array parameters a caller may pass as values (vargs_body); the body copies them (emit_vargs_fill)
  if (c.kind == Kind::Method && !c.vmask.empty() && region_data.empty()) {
    out << "  (let " << c.vmask << " long (call long &\"mrbbc_vargs_take\"))\n";
  }
  // the frame's base: the stack frame, or a heap frame (c.heap) that the record keeps, which the body then names by base
  const std::string base = c.heap ? c.fresh() : "$\"frame\"";
  if (c.heap) {
    out << "  (let " << base << " (ptr unsigned_char) (call (ptr unsigned_char) &\"" << (c.kind == Kind::Block ? "mrbbc_gc_enter_block" : "mrbbc_gc_enter_heap") << "\" $\"gcf\" (const long " << frame_regs + slot_values(c) << ")))\n";
    if (errors) {
      out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
    }
    if (c.kind == Kind::Method && region_data.empty()) {
      out << "  (eval (call void &\"mrbbc_method_frame\" $\"gcf\"))\n";
    }
  } else if (c.kind == Kind::Method && region_data.empty()) {
    const std::size_t n = frame_regs + slot_values(c);
    // the frame's size and the bind's shape in one word (mrbbc_method_enter_bind): 22 bits of shape, 9 of size, so the word
    // is a positive 32-bit long
    const unsigned long req = c.enter_shape & 0x3fUL;
    if (!c.enter_given.empty() && !errors && n < 512 && c.enter_shape < (1UL << 22) && word_layout() && g_enter_inline &&
        ((c.enter_shape >> 6) & 0x3fffUL) == 0 && req < n && n <= kEnterInlineMax) {
      // ENTER_INLINE: mrbbc_method_enter_bind's common case in place, the frame's size known here. In a word layout nil
      // is one word (word_of_tag), so after self and the arguments each register is one store; mrbbc_frame_link registers the
      // frame. Any other call (another count, keywords) takes mrbbc_method_enter_bind, which binds it in full.
      const std::string w = wty();
      const std::string ok = c.fresh(), kz = c.fresh(), same = c.fresh();
      out << "  (let " << c.enter_given << " long (const long 0))\n";
      out << "  (let " << ok << " bool (const bool 0))\n";
      out << "  (let " << kz << " bool (eq long %4 (const long 0)))\n";
      out << "  (if " << kz << " (then (let " << same << " bool (eq long %3 (const long " << req << "))) (set " << ok << " " << same << ")))\n";
      out << "  (if " << ok << " (then\n";
      for (unsigned long i = 0; i < n; ++i) {
        const std::string dp = c.fresh();
        out << "    (let " << dp << " (ptr " << w << ") (offset $\"frame\" " << i * g_value_bytes << "))\n";
        if (i <= req) {
          const std::string sp = c.fresh(), v = c.fresh();
          out << "    (let " << sp << " (ptr " << w << ") (offset %1 " << i * g_value_bytes << "))\n";
          out << "    (let " << v << " " << w << " (load " << w << " " << sp << "))\n";
          out << "    (store " << w << " " << dp << " " << v << ")\n";
        } else {
          out << "    (store " << w << " " << dp << " " << wconst(word_of_tag(kTagNil)) << ")\n";
        }
      }
      out << "    (eval (call void &\"mrbbc_frame_link\" $\"gcf\" $\"frame\" (const long " << n << ")))\n";
      const std::string full = c.fresh();
      out << "  ) (else\n";
      out << "    (let " << full << " long (call long &\"mrbbc_method_enter_bind\" $\"gcf\" $\"frame\" %1 %3 %4 (const long "
          << (c.enter_shape | (static_cast<unsigned long>(n) << 22)) << ")))\n";
      out << "    (set " << c.enter_given << " " << full << ")))\n";
    } else if (!c.enter_given.empty() && !errors && n < 512 && c.enter_shape < (1UL << 22)) {
      out << "  (let " << c.enter_given << " long (call long &\"mrbbc_method_enter_bind\" $\"gcf\" $\"frame\" %1 %3 %4 (const long "
          << (c.enter_shape | (static_cast<unsigned long>(n) << 22)) << ")))\n";
    } else {
      out << "  (eval (call void &\"mrbbc_method_enter\" $\"gcf\" $\"frame\" (const long " << n << ") %1))\n";
      if (errors) {
        out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
      }
      if (!c.enter_given.empty()) {
        const std::string r1 = c.fresh();
        out << "  (let " << r1 << " (ptr unsigned_char) (offset $\"frame\" " << kV() << "))\n"
            << "  (let " << c.enter_given << " long (call long &\"mrbbc_bind\" " << r1 << " %1 %3 %4 (const long "
            << c.enter_shape << ")))\n";
      }
    }
  } else {
    out << "  (eval (call void &\"mrbbc_gc_enter\" $\"gcf\" $\"frame\" (const long " << frame_regs + slot_values(c) << ")))\n";
    if (errors) {
      out << "  (eval (call void &\"mrbbc_error_roots\" $\"gcf\" $\"rerr\" $\"" << saved_error << "\"))\n";
    }
  }
  std::istringstream in(body);
  std::string line;
  const std::string ret = "(return)", leave = "(goto \"gc_leave\")";
  while (std::getline(in, line)) {
    // a heap frame is named by base in every line of the body
    if (c.heap) {
      for (std::size_t at = line.find("$\"frame\""); at != std::string::npos; at = line.find("$\"frame\"", at + base.size())) {
        line.replace(at, 8, base);
      }
    }
    // each use of a slot gets its address just before the line (a register per use keeps no pointer live across the body)
    for (std::size_t at = line.find("$\""); at != std::string::npos; at = line.find("$\"", at + 1)) {
      const std::size_t end = line.find('"', at + 2);
      if (end == std::string::npos) break;
      auto it = where.find(line.substr(at, end + 1 - at));
      if (it == where.end()) continue;
      const std::string r = c.fresh();
      out << "  (let " << r << " (ptr unsigned_char) (offset " << base << " " << it->second << "))\n";
      line.replace(at, it->first.size(), r);
    }
    for (std::size_t at = line.find(ret); at != std::string::npos; at = line.find(ret, at + leave.size())) {
      line.replace(at, ret.size(), leave);
    }
    out << line << "\n";
  }
  out << "  (label \"gc_leave\")\n";
  if (!region_data.empty()) {
    {
      // Hold pending exits before mrbbc_protect restores its caller's unwind state.
      // Words 72 and 80 point to the rooted value and home slots (see emit_protect).
      const std::string pv = c.fresh(), pval = c.fresh(), ph = c.fresh(), phome = c.fresh();
      out << "  (let " << pv << " (ptr (ptr unsigned_char)) (offset " << region_data << " 72))\n"
          << "  (let " << pval << " (ptr unsigned_char) (load (ptr unsigned_char) " << pv << "))\n"
          << "  (let " << ph << " (ptr (ptr unsigned_char)) (offset " << region_data << " 80))\n"
          << "  (let " << phome << " (ptr unsigned_char) (load (ptr unsigned_char) " << ph << "))\n"
          << "  (eval (call void &\"mrbbc_unwind_hold\" " << region_data << " " << pval << " " << phome << "))\n";
    }
    // A protected region returns to mrbbc_protect with status 1 unless it set another (a jump out sets its exit, the end of
    // the region sets -1, and a return leaves 0): the outer function dispatches on it.
    const std::string sp = c.fresh(), s = c.fresh(), z = c.fresh();
    out << "  (let " << sp << " (ptr unsigned_char) (offset " << region_data << " 0))\n"
        << "  (let " << s << " long (load long " << sp << "))\n  (let " << z << " bool (eq long " << s << " (const long 0)))\n"
        << "  (if " << z << " (then (store long " << sp << " (const long 1))))\n";
  }
  out << "  (eval (call void &\"" << (c.open_frame ? "mrbbc_gc_leave_open" : "mrbbc_gc_leave") << "\" $\"gcf\"))\n  (return)\n";
  return out.str();
}

// A method, the main program or a block whose catch table is one `rescue` (type 0) or `ensure` (type 1) handler is lowered
// with a protected region (lower_irep); several handlers are nested mode's (nested_regions) or mixed mode's (split_catches).
// A class body takes a rescue (`defined?(Const)` is one: a GETCONST whose NameError gives nil) but not an ensure.
bool rescue_region(const mrb::Irep &irep, Kind kind) {
  if (kind == Kind::Class) return irep.catches.size() == 1 && irep.catches[0].type == 0;
  return (kind == Kind::Method || kind == Kind::Main || kind == Kind::Block) && irep.catches.size() == 1 &&
         (irep.catches[0].type == 0 || irep.catches[0].type == 1);
}
// Several rescue catches (type 0) of a method or the main program, each a protected region (lower_irep). Their ranges are nested
// or disjoint with distinct starts, and each handler is at or after its body's end. A region nested in another is protected by
// the outer region's own function (nested mode).
// Two or more ensures (type 1) of a method, the main program or a block are nested mode's too (several_ensures): each ensure is a
// region whose handler is its clause, [its target, the RAISEIF that ends the clause], in the region's parent.
bool several_ensures(const mrb::Irep &irep, Kind kind) {
  if (!(kind == Kind::Method || kind == Kind::Main || kind == Kind::Block)) return false;
  return std::count_if(irep.catches.begin(), irep.catches.end(), [](const mrb::Catch &h) { return h.type == 1; }) >= 2;
}
bool nested_regions(const mrb::Irep &irep, Kind kind) {
  if (!((kind == Kind::Method || kind == Kind::Main || kind == Kind::Block || kind == Kind::Class) && irep.catches.size() >= 2)) {
    return false;
  }
  const bool ensures = several_ensures(irep, kind);
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 1 && ensures) {
      if (h.begin >= h.end || h.target != h.end) return false;
      continue;
    }
    if (h.type != 0 || h.begin >= h.end || h.target < h.end) return false;
  }
  for (const mrb::Catch &a : irep.catches) {
    for (const mrb::Catch &b : irep.catches) {
      if (&a == &b) continue;
      const bool disjoint = a.end <= b.begin || b.end <= a.begin;
      const bool nested = (b.begin <= a.begin && a.end <= b.end) || (a.begin <= b.begin && b.end <= a.end);
      if (!disjoint && !nested) return false;
    }
  }
  return true;
}
// The region's handler is an ensure clause (type 1): it runs on every exit of the body and re-raises the body's error.
bool ensure_region(const mrb::Irep &irep, Kind kind) {
  return rescue_region(irep, kind) && irep.catches[0].type == 1;
}
// An ensure with rescues: one ensure catch (type 1) of a method, the main program or a block (base[0]), the rescue that shares
// its first pc if there is one (base[1]: a rescue inside an ensure, `begin body; rescue; h; ensure; e; end`, whose shape
// rescue_ensure_shape checks), and the other rescue catches (extra), which lower_irep lowers as nested mode's regions inside
// the regions of the ensure or in the function's code (mixed mode). False for any other catch table.
bool split_catches(const mrb::Irep &irep, Kind kind, std::vector<mrb::Catch> &base, std::vector<mrb::Catch> &extra) {
  base.clear();
  extra.clear();
  if (!(kind == Kind::Method || kind == Kind::Main || kind == Kind::Block) || irep.catches.size() < 2) return false;
  const mrb::Catch *e = nullptr, *r = nullptr;
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 1) {
      if (e != nullptr) return false;
      e = &h;
    } else if (h.type != 0) {
      return false;
    }
  }
  if (e == nullptr) return false;
  for (const mrb::Catch &h : irep.catches) {
    if (h.type == 0 && h.begin == e->begin && h.end <= e->end && (r == nullptr || h.end > r->end)) r = &h;
  }
  base.push_back(*e);
  if (r != nullptr) base.push_back(*r);
  for (const mrb::Catch &h : irep.catches) {
    if (&h != e && &h != r) extra.push_back(h);
  }
  return true;
}

// The pcs of a rescue inside an ensure, as lower_irep lowers them.
struct RescueEnsure {
  std::size_t rb = 0, re = 0, rt = 0;  // the body [rb, re) (its normal exit is the jump at re) and the rescue clause at rt
  std::size_t ens = 0;                 // the ensure clause
  std::size_t rb2 = 0, re2 = 0;        // the rescue clause's region [rb2, re2): its class tests and bodies
  std::size_t nomatch = 0;             // the clause's RAISEIF, where an unmatched error goes
  std::size_t els = 0;                 // an else clause [els, ens) after the RAISEIF (0: none), which the body's exit jumps to
};

// Checks that a rescue inside an ensure has the shape lower_irep lowers, and fills in its pcs. The body [rb, re) is followed by
// one JMP to the ensure clause (or to the else clause). The rescue clause at rt starts with EXCEPT; its region [rt + 2, j) holds
// the class tests and the bodies, and j is the JMP to the ensure clause that ends the clause, right before the clause's one
// RAISEIF (nomatch), after which an else clause may come. Any other shape (code between the body and the rescue clause, a
// clause that ends otherwise) returns the reason it is refused, and "" when it is lowered.
// The handlers of further rescues (mixed mode) are not the clause's: `other` says whether a pc is in one of them.
std::string rescue_ensure_shape(const std::vector<mrb::Catch> &base, const std::vector<mrb::Insn> &insns,
                                const std::set<std::size_t> &starts, const std::function<bool(std::size_t)> &other,
                                RescueEnsure &out) {
  const mrb::Catch *rc = nullptr, *ec = nullptr;
  for (const mrb::Catch &h : base) (h.type == 0 ? rc : ec) = &h;
  if (rc == nullptr || ec == nullptr) return "a rescue inside an ensure needs one rescue and one ensure catch";
  out.rb = rc->begin;
  out.re = rc->end;
  out.rt = rc->target;
  out.ens = ec->target;
  if (ec->begin != rc->begin || ec->end != ec->target) {
    return "a rescue inside an ensure whose ensure does not cover the body from its first pc is not lowered yet";
  }
  if (!(out.rb > 0 && out.rb < out.re && out.re < out.rt && out.rt < out.ens) || !starts.count(out.rb) ||
      !starts.count(out.re) || !starts.count(out.rt) || !starts.count(out.ens)) {
    return "a rescue inside an ensure whose clauses are not in order is not lowered yet";
  }
  auto at = [&](std::size_t pc) -> const mrb::Insn * {
    for (const mrb::Insn &in : insns) {
      if (in.pc == pc) return &in;
    }
    return nullptr;
  };
  const mrb::Insn *ex = at(out.rt);
  if (ex == nullptr || ex->op != mrb::OP_EXCEPT) return "a rescue clause that does not start with EXCEPT is not lowered yet";
  out.rb2 = out.rt + ex->len;
  int raises = 0, excepts = 0;
  for (const mrb::Insn &in : insns) {
    if (in.pc < out.rt || in.pc >= out.ens || other(in.pc)) continue;
    if (in.op == mrb::OP_RAISEIF) {
      ++raises;
      out.nomatch = in.pc;
    }
    if (in.op == mrb::OP_EXCEPT) ++excepts;
  }
  if (raises != 1 || excepts != 1) return "a rescue clause with more than one handler is not lowered yet";
  const mrb::Insn *raise_in = at(out.nomatch);
  if (raise_in == nullptr || out.nomatch + raise_in->len > out.ens) {
    return "a rescue clause whose unmatched error is not re-raised right before its ensure clause is not lowered yet";
  }
  // an else clause is the code between the RAISEIF and the ensure clause: the body's exit jumps to it, and it falls into the
  // ensure clause
  if (out.nomatch + raise_in->len != out.ens) out.els = out.nomatch + raise_in->len;
  const mrb::Insn *gap = at(out.re);
  if (gap == nullptr || gap->op != mrb::OP_JMP || jump_target(*gap, s16(gap->args[0])) != (out.els != 0 ? out.els : out.ens) ||
      gap->pc + gap->len != out.rt) {
    return "a rescue inside an ensure whose body does not end in one jump to its ensure clause or its else clause (code between "
           "the body and the rescue clause) is not lowered yet";
  }
  if (out.els != 0) {
    for (const mrb::Insn &in : insns) {
      if (in.pc >= out.els && in.pc < out.ens && !other(in.pc) &&
          (in.op == mrb::OP_EXCEPT || in.op == mrb::OP_RAISEIF || in.op == mrb::OP_RESCUE)) {
        return "an else clause with a handler of its own in a rescue inside an ensure is not lowered yet";
      }
    }
  }
  const mrb::Insn *end_jump = nullptr;
  for (const mrb::Insn &in : insns) {
    if (in.pc + in.len == out.nomatch) end_jump = &in;
  }
  if (end_jump == nullptr || end_jump->op != mrb::OP_JMP || jump_target(*end_jump, s16(end_jump->args[0])) != out.ens ||
      end_jump->pc <= out.rb2) {
    return "a rescue clause that does not end in a jump to its ensure clause is not lowered yet";
  }
  out.re2 = end_jump->pc;
  return "";
}

// A protected region of an irep (lower_irep): its instructions [begin, end) are the function `fn` (the code is ctx), which
// mrbbc_protect runs; a raise in it goes to the pc `fail`. `exits` are the targets outside it that its instructions jump to
// (pcs, or the iseq end), and `dispatch` is the label after the protect call that reads the region's status.
struct Region {
  std::size_t begin = 0, end = 0, fail = 0;
  std::string fn, dispatch;
  std::set<std::size_t> exits;
  std::unique_ptr<Ctx> ctx;
  // nested mode (nested_regions): the record slot of this region's protect call (in its parent's function), the local that
  // holds the shared error record in its own function, its parent region (nullptr: the function), and its depth
  std::string rec, errp;
  Region *parent = nullptr;
  std::size_t depth = 0;
  // an ensure of several_ensures: its clause starts with EXCEPT R(ereg) at fail and ends with the RAISEIF at eraise; esave is the
  // record of its body's error and eexc the root of its exception (both in its parent's function), and the clause's exit check
  // (emit_ensure_resume) is at the labels "eq<tag>" (the check) and "ec<tag>" (the code after the RAISEIF)
  bool ens = false;
  std::size_t eraise = 0, elen = 0;
  unsigned ereg = 0;
  std::string tag;
};

// Whether region `inner` is inside region `outer` (strictly): outer is an ancestor of inner.
bool region_inside(const Region *inner, const Region *outer) {
  for (const Region *p = inner->parent; p != nullptr; p = p->parent) {
    if (p == outer) return true;
  }
  return false;
}

bool lambda_is_strict(const mrb::Irep &body);

// Whether a body makes a closure that keeps its frame: a block, or a lambda that is not strict (lambda_is_strict).
bool makes_frame_closure(const mrb::Irep &irep) {
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    if (in.op == mrb::OP_BLOCK) return true;
    if (in.op == mrb::OP_LAMBDA && !lambda_is_strict(child_at(irep, in.args[1], in.pc))) return true;
  }
  return false;
}

// Whether a lambda body can be a strict closure (mrbbc_lambda): it reads or writes no local, block or RETURN_BLK of its creator,
// has no catch table, and takes only required and optional parameters.
bool lambda_is_strict(const mrb::Irep &body) {
  if (subtree_has(body, [](const mrb::Insn &i) { return i.op == mrb::OP_GETUPVAR || i.op == mrb::OP_SETUPVAR ||
                                                     i.op == mrb::OP_BLKPUSH; })) {
    return false;
  }
  if (!body.catches.empty()) return false;
  Params lp;
  if (!body_params(body, lp) || lp.kd != 0 || lp.kdict || lp.noblock || lp.blk) return false;
  for (const mrb::Irep &child : body.reps) {
    if (subtree_has(child, [](const mrb::Insn &i) { return i.op == mrb::OP_RETURN_BLK; })) return false;
  }
  return true;
}

// Builtin iterators as loops in the caller (iter_inline). `recv.each { |x| }`, `map`/`collect`, `each_with_index`,
// `select`/`filter`, `reject`, `inject`/`reduce` (with or without an initial value), `sum`, `count`, `any?`, `all?`,
// `each_with_object(obj)`, `each_pair`, `each_key`, `each_value`, `n.times`, `upto(m)`, `downto(m)` and `step(m[, by])` of a
// name the program does not define (the closed world of the builtins lower_send already takes) run the block with no
// closure and no yield: a loop in the caller steps the receiver (mrbbc_it_begin, mrbbc_it_next, in a slot of the frame) and
// calls the block's function mrb_bN directly with the frames a closure would give it. The BLOCK right before the call is
// emitted only on the other path: when the receiver is not the builtin's (a Set, a Lazy, a String, an Array of an
// Enumerator's several values ...; mrbbc_it_begin says so at run time) the closure is made and lower_send's call runs, as
// before. each takes an Array, a Hash (its pairs) and a Range of Integers; the other Array methods take an Array only.
//
// A site: the SENDB's BLOCK is the instruction before it and writes its block register (a temporary), no jump lands on the
// SENDB, and the block is one the direct call runs as mrbbc_yield would (iter_block_ok). The creator is a method, the main
// program or a block (not a lambda's or a define_method's body, nor a block in one): a block made by a block gets the
// creator's frame, its home (%4) and, when it reads it (iter_needs_disp), a disp made in a slot of the creator
// (mrbbc_it_disp), as mrbbc_block_nested would make the closure's.
enum IterKind : int {
  kItEach = 0, kItMap = 1, kItTimes = 2, kItUpto = 3, kItDownto = 4, kItEachWithIndex = 5, kItSelect = 6, kItReject = 7,
  kItInjectInit = 8, kItInject = 9, kItSum = 10, kItCount = 11, kItAny = 12, kItAll = 13, kItEachWithObject = 14,
  kItStep1 = 15, kItStep2 = 16, kItEachPair = 17, kItEachKey = 18, kItEachValue = 19
};
constexpr int kItPairs2 = 256;        // the runtime's MRBBC_IT_PAIRS2
constexpr std::size_t kItSlots = 10;  // the runtime's MRBBC_IT_SLOTS
struct IterSite {
  std::size_t block_pc = 0;
  int kind = kItEach;
  const mrb::Irep *body = nullptr;
  unsigned nargs = 0;   // the call's arguments (R[a+1] ..)
  bool pairs2 = false;  // the block has exactly two required parameters: Hash#each passes the key and the value as two
  bool disp = false;    // the block reads a disp (iter_needs_disp): the site fills one in a slot of the creator
  bool open = false;    // the other path's closure is opened (mrbbc_clo_open) on a frame on the stack (iter_open_frame)
  // the receiver is a copy of a rest parameter that is not made (vrest_iter_site): the IR names of its extra registers and
  // of R(rest), and whether the call's value (each's receiver) is read
  std::string vext, vrest;
  bool vval = false;
};

// The kind of a builtin iterator call of n arguments with a block, -1 for none.
int iter_kind_of(const std::string &name, unsigned n) {
  if (n == 0) {
    if (name == "each") return kItEach;
    if (name == "map" || name == "collect") return kItMap;
    if (name == "times") return kItTimes;
    if (name == "each_with_index") return kItEachWithIndex;
    if (name == "select" || name == "filter") return kItSelect;
    if (name == "reject") return kItReject;
    if (name == "inject" || name == "reduce") return kItInject;
    if (name == "sum") return kItSum;
    if (name == "count") return kItCount;
    if (name == "any?") return kItAny;
    if (name == "all?") return kItAll;
    if (name == "each_pair") return kItEachPair;
    if (name == "each_key") return kItEachKey;
    if (name == "each_value") return kItEachValue;
  } else if (n == 1) {
    if (name == "upto") return kItUpto;
    if (name == "downto") return kItDownto;
    if (name == "inject" || name == "reduce") return kItInjectInit;
    if (name == "each_with_object") return kItEachWithObject;
    if (name == "step") return kItStep1;
  } else if (n == 2 && name == "step") {
    return kItStep2;
  }
  return -1;
}

// Whether a block run directly reads the disp it is given: at depth 3 and more its upvars past level 1 are there
// (mrbbc_upframe), and a block it makes (a closure, or a block it runs directly) takes it on (mrbbc_block_nested,
// mrbbc_it_disp). At depth 1 and 2 the frame and the home are enough.
bool iter_needs_disp(const Shared &sh, const mrb::Irep &body) {
  return sh.depth.at(&body) >= 3 || makes_frame_closure(body);
}

// Whether a block may be the creator of sites: a block that is not a lambda's or a define_method's body and not in one (their
// frames, returns and upvars are their own).
bool iter_block_creator_ok(const Shared &sh, const mrb::Irep &irep) {
  for (const mrb::Irep *b = &irep; b != nullptr && sh.block_ids.count(b) != 0;) {
    if (sh.lambda_bodies.count(b) != 0 || sh.dm_bodies.count(b) != 0) return false;
    const auto it = sh.creator.find(b);
    b = it == sh.creator.end() ? nullptr : it->second;
  }
  return sh.depth.count(&irep) != 0;
}

std::map<std::size_t, IterSite> iter_inline_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                                                  Kind kind);

// Whether every closure a function makes is the block of an iter_inline site whose other path keeps it no longer than the call:
// the builtins of the other path (mrbbc_iter, mrbbc_iter2, mrbbc_each_with_index, mrbbc_blk_misc, mrbbc_int_times,
// mrbbc_int_step and the Hash, Range and Set paths) yield the block during the call and keep no reference to it. map, select
// and reject are not: a Lazy's keeps its block in the Enumerator. Such a frame stays on the stack: no closure outlives the
// call, and the loop's direct calls get the frame as the closure would.
bool iter_stack_frame(const mrb::Irep &irep, const std::map<std::size_t, IterSite> &sites) {
  std::map<std::size_t, int> kind_at;
  for (const auto &e : sites) kind_at[e.second.block_pc] = e.second.kind;
  bool any = false;
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(irep, in.args[1], in.pc))) continue;
    const auto k = kind_at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == kind_at.end() || k->second == kItMap || k->second == kItSelect ||
        k->second == kItReject) {
      return false;
    }
    any = true;
  }
  return any;
}

bool iter_open_whole(const Shared &sh, const mrb::Irep &body);
// mrbbc_yield does no more for the block than the direct call: it has no &b (mrbbc_blk_param reads the yield's handed block)
// and no keyword parameters (mrbbc_dm_kw), and is not a lambda's or a define_method's body. Its frame is on the stack (a heap
// block takes its closure from mrbbc_blk_enter): it makes no closure, or only blocks of its own sites that keep its frame on the
// stack (iter_stack_frame), so the loop of a block that runs another directly is inlined too.
bool iter_block_ok(const Shared &sh, const mrb::Irep &body) {
  if (sh.lambda_bodies.count(&body) != 0 || sh.dm_bodies.count(&body) != 0) return false;
  const auto d = sh.depth.find(&body);
  if (d == sh.depth.end() || d->second < 1 || d->second > kMaxDepth) return false;
  if (makes_frame_closure(body) && !iter_stack_frame(body, iter_inline_sites(sh, body, mrb::decode_iseq(body), Kind::Block)) &&
      !iter_open_whole(sh, body))
    return false;
  const std::vector<mrb::Insn> b = mrb::decode_iseq(body);
  if (!b.empty() && b[0].op == mrb::OP_ENTER) {
    Params lp;
    if (!body_params(body, lp) || lp.blk || lp.noblock || lp.kd != 0 || lp.kdict) return false;
  }
  return true;
}

// The iter_inline sites of a function, by the pc of their SENDB.
std::map<std::size_t, IterSite> iter_inline_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                                                  Kind kind) {
  std::map<std::size_t, IterSite> out;
  if (kind != Kind::Method && kind != Kind::Main && kind != Kind::Block) return out;
  if (kind == Kind::Block && !iter_block_creator_ok(sh, irep)) return out;
  std::set<std::size_t> landing, enum_sites;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &q = insns[i];
    if (is_jump_op(q.op)) {
      const std::uint32_t off = (q.op == mrb::OP_JMP || q.op == mrb::OP_JMPUW) ? q.args.at(0) : q.args.at(1);
      landing.insert(jump_target(q, s16(off)));
    }
    if (const std::size_t e = enum_each_site(insns, irep, i)) enum_sites.insert(insns[e].pc);
  }
  for (const mrb::Catch &h : irep.catches) {
    landing.insert(h.begin);
    landing.insert(h.end);
    landing.insert(h.target);
  }
  for (std::size_t j = 1; j < insns.size(); ++j) {
    const mrb::Insn &in = insns[j], &prev = insns[j - 1];
    if (in.op != mrb::OP_SENDB || prev.op != mrb::OP_BLOCK || in.ext != 0 || prev.ext != 0) continue;
    const unsigned a = in.args[0], n = in.args[2] & 0x0f, k = in.args[2] >> 4;
    if (k != 0) continue;
    const std::string &name = sym_at(irep, in.args[1], in.pc);
    const int ik = iter_kind_of(name, n);
    if (ik < 0 || prev.args[0] != block_reg(a, n, 0) || prev.args[0] < irep.nlocals) continue;
    if (sh.defined.count(name) != 0 || sh.native_names.count(name) != 0) continue;
    if (landing.count(in.pc) != 0 || enum_sites.count(in.pc) != 0) continue;
    // each_with_index of a blockless map, each, select ... is that call's with_index (mrbbc_with_index, lower_irep's fusion)
    if (ik == kItEachWithIndex) {
      bool fused = false;
      for (std::size_t q = j >= 10 ? j - 10 : 0; q + 1 < j; ++q) {
        const mrb::Insn &w = insns[q];
        if ((w.op != mrb::OP_SEND0 && w.op != mrb::OP_SEND) || w.args.size() < 2 || w.args[0] != a) continue;
        if (w.op == mrb::OP_SEND && (w.args.size() < 3 || w.args[2] != 0)) continue;
        const std::string &wn = sym_at(irep, w.args[1], w.pc);
        fused = fused || wn == "map" || wn == "each" || wn == "select" || wn == "filter" || wn == "reject" ||
                wn == "filter_map" || wn == "flat_map";
      }
      if (fused) continue;
    }
    const mrb::Irep &body = child_at(irep, prev.args[1], prev.pc);
    if (!iter_block_ok(sh, body)) continue;
    IterSite s{prev.pc, ik, &body, n, false, false, false, {}, {}, false};
    if (kind == Kind::Block && iter_needs_disp(sh, body)) {
      // the disp is a slot of the function's own (not of a protected region's)
      if (!irep.catches.empty()) continue;
      s.disp = true;
    }
    Params lp;
    // (each of a Hash, and its map, select, reject, sum, count, any? and all?: one argument, the pair)
    s.pairs2 = (ik == kItEach || ik == kItEachPair || ik == kItMap || ik == kItSelect || ik == kItReject || ik == kItSum ||
                ik == kItCount || ik == kItAny || ik == kItAll) && body_params(body, lp) && lp.req == 2 && lp.opt == 0 && lp.rest == 0 &&
               lp.post == 0;
    out[in.pc] = s;
  }
  return out;
}

// Float block results (docs/notes/mrbbc-pathb.md, "Float block results and Float readers"): a block that an inline loop of
// sum, inject (with or without a value) or map runs (iter_inline_sites of its creator) and whose RETURN may come right after
// a + - * / (or returns a local such a result is moved into) takes the loop's request on entry (root_frame, mrbbc_fret_take)
// and gives its Float unboxed (the method protocol of flt_ret: emit_fret_give at its RETURN). An inject block of exactly two
// required parameters, whose first (R1, the accumulator) no nested block reads or sets, also takes the accumulator the loop
// staged (mrbbc_fret_ask_fpin; bit 2 of the request it takes) as an unboxed local. Blocks with a catch table are left alone.
const FltBlk &flt_blk(Shared &sh, const mrb::Irep &body) {
  const auto found = sh.flt_blk.find(&body);
  if (found != sh.flt_blk.end()) return found->second;
  FltBlk f;
  bool int_start = false;  // (below)
  auto int_load = [](int op) {
    return op == mrb::OP_LOADI__1 || op == mrb::OP_LOADI8 || op == mrb::OP_LOADINEG || op == mrb::OP_LOADI16 ||
           op == mrb::OP_LOADI32 || (op >= mrb::OP_LOADI_0 && op <= mrb::OP_LOADI_7);
  };
  const auto cr = sh.creator.find(&body);
  if (flt_inline() && body.catches.empty() && cr != sh.creator.end() && sh.lambda_bodies.count(&body) == 0 &&
      sh.dm_bodies.count(&body) == 0 && sh.class_blocks.count(&body) == 0 && sh.block_ids.count(&body) != 0) {
    const mrb::Irep &cre = *cr->second;
    const Kind k = sh.block_ids.count(&cre) != 0    ? Kind::Block
                   : sh.method_ids.count(&cre) != 0 ? Kind::Method
                   : sh.class_ids.count(&cre) != 0  ? Kind::Class
                                                    : Kind::Main;
    const std::vector<mrb::Insn> ci = mrb::decode_iseq(cre);
    for (const auto &e : iter_inline_sites(sh, cre, ci, k)) {
      const int ik = e.second.kind;
      if (e.second.body != &body || (ik != kItSum && ik != kItInject && ik != kItInjectInit && ik != kItMap)) continue;
      f.kind = ik;
      // inject(0) { }: an Integer literal starts the accumulator (an Integer loop, unless the block has a Float literal)
      for (std::size_t q = 1; q < ci.size(); ++q) {
        if (ci[q].pc == e.second.block_pc && ik == kItInjectInit && int_load(ci[q - 1].op)) int_start = true;
        // (1..n).map { }: a Range made right before the block gives Integers (a Float Range cannot be walked), so its
        // block's value is a Float only through a Float literal (below)
        if (ci[q].pc == e.second.block_pc && (ci[q - 1].op == mrb::OP_RANGE_INC || ci[q - 1].op == mrb::OP_RANGE_EXC))
          int_start = true;
      }
    }
  }
  if (f.kind >= 0) {
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
    auto arith = [](const mrb::Insn &m) {
      return m.op == mrb::OP_ADD || m.op == mrb::OP_SUB || m.op == mrb::OP_MUL || m.op == mrb::OP_DIV;
    };
    std::set<std::uint32_t> locals;  // the locals an operator's result is moved into right after it
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_MOVE && arith(insns[i - 1]) && insns[i - 1].args.at(0) == in.args.at(1)) locals.insert(in.args.at(0));
    }
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_RETURN) continue;
      const std::uint32_t r = in.args.at(0);
      if (locals.count(r) != 0 || (arith(insns[i - 1]) && insns[i - 1].args.at(0) == r)) f.ret = true;
      // `x * 2`: an operator of an Integer literal is likely Integer arithmetic (below)
      if (i >= 2 && arith(insns[i - 1]) && insns[i - 1].args.at(0) == r && int_load(insns[i - 2].op) &&
          insns[i - 2].args.at(0) == r + 1)
        int_start = true;
    }
    // A block with no Float literal whose value is likely an Integer (see above) is left alone: asking costs an Integer
    // loop a request at each step, and the block a take.
    bool flt_lit = false;
    for (const mrb::Insn &in : insns) {
      if (in.op == mrb::OP_LOADL && pool_at(body, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float) flt_lit = true;
    }
    if (int_start && !flt_lit) f.ret = false;
    Params lp;
    if (f.ret && (f.kind == kItInject || f.kind == kItInjectInit) && body.nlocals > 2 && body_params(body, lp) && lp.req == 2 &&
        lp.opt == 0 && lp.rest == 0 && lp.post == 0 && lp.kd == 0 && !lp.kdict && !lp.blk && !lp.noblock &&
        !insns.empty() && insns[0].op == mrb::OP_ENTER) {
      bool upvar = false;
      std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
        for (const mrb::Irep &child : ir.reps) {
          for (const mrb::Insn &in : mrb::decode_iseq(child)) {
            if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == 1) upvar = true;
          }
          scan(child);
        }
      };
      scan(body);
      f.fpin = !upvar;
    }
  }
  return sh.flt_blk[&body] = f;
}

// Float upvars of blocks (docs/notes/mrbbc-pathb.md, "Float upvars of blocks"): `s = 0.0; xs.each { |x| s += x * k }`
// boxed a Float at each step, for the SETUPVAR. A local L of a body (not a class body) that a block sets with SETUPVAR right
// after a + - * / of the value is a pvf local of the body when every GETUPVAR and SETUPVAR of it, in every block, is one
// lower_irep's pvf code takes (level 0, the frame %3; or level 1 of a block at depth 2, the home %4), and no block in the
// body reads its registers with ARGARY. Its slot may hold a private box (mrbrt.c's mrbbc_pvf_set): a Float box no other
// value references, which such a SETUPVAR of an operator's unboxed result writes in place. Every read that copies the slot
// out makes the box an ordinary Float first (mrbbc_pvf_expose): the body's own reads of L, and a block's GETUPVAR whose
// reader is not a Float operator; a GETUPVAR that a Float operator reads takes the double (the register keeps an older
// value), so the box goes nowhere. The block's value after `s += x` (RETURN of the SETUPVAR's register) is given as a double
// when its caller asked (pvf_ret: the inline loops of each and the other iterators whose block value is dropped ask), and
// is otherwise the slot's box, exposed: the value is the local's object, as before.
const std::map<const mrb::Irep *, std::set<std::uint32_t>> &pvf_all(Shared &sh) {
  if (sh.pvf_done) return sh.pvf;
  sh.pvf_done = true;
  if (!flt_inline()) return sh.pvf;
  std::set<std::pair<const mrb::Irep *, std::uint32_t>> cand, bad;
  std::set<const mrb::Irep *> bad_owner;
  std::set<std::pair<const mrb::Irep *, std::uint32_t>> floaty;
  for (const auto &e : sh.creator) {
    const mrb::Irep &b = *e.first;
    const auto dt = sh.depth.find(&b);
    const unsigned d = dt != sh.depth.end() && dt->second > 0 ? static_cast<unsigned>(dt->second) : 0;
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(b);
    bool flt_lit = false;
    for (const mrb::Insn &in : insns) {
      flt_lit = flt_lit || (in.op == mrb::OP_LOADL && pool_at(b, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float);
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_ARGARY) {
        for (unsigned lv = 0; lv < d; ++lv) bad_owner.insert(upvar_body(sh, b, lv));
      }
      if ((in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR) || in.args.at(2) >= d) continue;
      const unsigned lv = in.args.at(2);
      const std::pair<const mrb::Irep *, std::uint32_t> key{upvar_body(sh, b, lv), in.args.at(1)};
      if (!(lv == 0 || (d == 2 && lv == 1))) bad.insert(key);
      const bool arith = i > 0 && (insns[i - 1].op == mrb::OP_ADD || insns[i - 1].op == mrb::OP_SUB ||
                                   insns[i - 1].op == mrb::OP_MUL || insns[i - 1].op == mrb::OP_DIV);
      if (in.op == mrb::OP_SETUPVAR && arith && insns[i - 1].args.at(0) == in.args.at(0)) {
        cand.insert(key);
        if (flt_lit) floaty.insert(key);
      }
    }
  }
  for (const auto &k : cand) {
    if (bad.count(k) != 0 || bad_owner.count(k.first) != 0 || sh.class_ids.count(k.first) != 0 || k.second < 1 ||
        k.second >= k.first->nlocals)
      continue;
    // (a local of Integers is left alone: its block pays the tests for nothing. A Float is likely when the body loads a
    // Float literal into it or a block that sets it has a Float literal.)
    bool lit = floaty.count(k) != 0;
    for (const mrb::Insn &in : mrb::decode_iseq(*k.first)) {
      lit = lit || (in.op == mrb::OP_LOADL && in.args.at(0) == k.second &&
                    pool_at(*k.first, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Float);
    }
    if (!lit) continue;
    sh.pvf[k.first].insert(k.second);
  }
  return sh.pvf;
}

// a value word's copy from src to dst, as statements that may be in a branch (where the C emitter takes no copy)
std::string pvf_word_copy(Ctx &c, const std::string &dst, const std::string &src) {
  const std::string wt = wty(), sp = c.fresh(), w = c.fresh(), dp = c.fresh();
  return "(let " + sp + " (ptr " + wt + ") (offset " + src + " 0)) (let " + w + " " + wt + " (load " + wt + " " + sp + ")) (let " +
         dp + " (ptr " + wt + ") (offset " + dst + " 0)) (store " + wt + " " + dp + " " + w + ")";
}

// *p = the double d for a pvf local (SETUPVAR of an operator's unboxed result): in place when the slot holds a private box
// (a Float whose header has the bit of mrbrt.c's mrbbc_pvf_set), else mrbbc_pvf_set makes one
void pvf_set(Ctx &c, const std::string &p, const std::string &d) {
  const std::string wt = wty(), w = load_word(c, p);
  const std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), done = c.fresh();
  c.line("(let " + done + " bool (const bool 0))");
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  const std::string pp = c.fresh(), o = c.fresh(), kp = c.fresh(), k = c.fresh(), is = c.fresh(), fp = c.fresh(), f = c.fresh(),
                    fm = c.fresh(), mine = c.fresh(), dp = c.fresh();
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + p + " 0))");
  c.line("(let " + o + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + o + " -4))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcFlt) + ")))");
  c.line("(if " + is + " (then");
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + o + " -3))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 16)))");
  c.line("(let " + mine + " bool (ne unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + mine + " (then (let " + dp + " (ptr double) (offset " + o + " 0)) (store double " + dp + " " + d + ") (set " +
         done + " (const bool 1))))))))))");
  c.line("(if " + done + " (then) (else (eval (call void &\"mrbbc_pvf_set\" " + p + " " + d + "))))");
}

// The frame (%3 or %4) of the pvf local an upvar instruction of the block `irep` names, or "".
std::string pvf_frame(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (in.op != mrb::OP_GETUPVAR && in.op != mrb::OP_SETUPVAR) return "";
  const auto dt = sh.depth.find(&irep);
  if (dt == sh.depth.end() || dt->second <= 0 || in.args.at(2) >= static_cast<unsigned>(dt->second)) return "";
  const unsigned lv = in.args.at(2);
  if (!(lv == 0 || (dt->second == 2 && lv == 1))) return "";
  const auto &all = pvf_all(sh);
  const auto o = all.find(upvar_body(sh, irep, lv));
  if (o == all.end() || o->second.count(in.args.at(1)) == 0) return "";
  return lv == 0 ? "%3" : "%4";
}

// Whether a block gives the Float of `s += x` as its value when asked: a SETUPVAR of a pvf local right after a + - * / of
// its register, followed by the RETURN of that register (a block with no catch table).
bool pvf_ret(Shared &sh, const mrb::Irep &body) {
  const auto found = sh.pvf_ret.find(&body);
  if (found != sh.pvf_ret.end()) return found->second;
  bool ok = false;
  if (flt_inline() && body.catches.empty() && sh.block_ids.count(&body) != 0) {
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
    for (std::size_t i = 1; i + 1 < insns.size() && !ok; ++i) {
      const mrb::Insn &in = insns[i], &p = insns[i - 1], &r = insns[i + 1];
      ok = (p.op == mrb::OP_ADD || p.op == mrb::OP_SUB || p.op == mrb::OP_MUL || p.op == mrb::OP_DIV) &&
           p.args.at(0) == in.args.at(0) && r.op == mrb::OP_RETURN && r.args.at(0) == in.args.at(0) &&
           !pvf_frame(sh, body, in).empty();
    }
  }
  return sh.pvf_ret[&body] = ok;
}

// The loop of a site whose block may give its Float result (flt_blk), run first, before the site's own loop (emit_iter_inline):
// each call of the block asks for the Float (mrbbc_fret_ask; for an inject block that takes the accumulator unboxed,
// flt_blk's fpin, mrbbc_fret_ask_fpin stages it with the request). While the block gives one, sum and inject keep the
// accumulator in acc's double (st[7] then holds an older value, still valid for the collector) and map pushes it as an
// unboxed item of its result (mrbbc_it_push_flt). At the first value the block does not give so (an Integer, a String, nil),
// the accumulator is boxed into st[7], that value takes the site's own step and the site's own loop (l_loop) goes on with
// the next item, so a loop of Integers pays one request. The end and a break box the accumulator and go to l_end.
void emit_flt_iter_loop(Ctx &c, Shared &sh, const IterSite &s, const std::string &st, const std::string &kind,
                        const std::string &argc, const std::string &home, const std::string &disp, const std::string &l_loop,
                        const std::string &l_end) {
  const FltBlk &b = flt_blk(sh, *s.body);
  if (!b.ret || b.kind != s.kind) return;
  // (an inject block that does not take the accumulator unboxed reads it from its argument, which must then be boxed)
  const bool inject = s.kind == kItInject || s.kind == kItInjectInit, map = s.kind == kItMap;
  if (inject && !b.fpin) return;
  const Unboxed acc = map ? Unboxed{} : unboxed_pair(c);
  const std::string l_f = done_label(c), l_fend = done_label(c);
  c.line("(label " + l_f + ")");
  const std::string more = c.fresh(), done = c.fresh();
  if (!s.vext.empty()) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_vstep\" " + st + " " + s.vext + "))");  // (vrest_iter_site)
  } else {
    c.line("(let " + more + " int (call int &\"" + (inject ? "mrbbc_it_next" : "mrbbc_it_ary") + "\" " + st + "))");
  }
  c.line("(let " + done + " bool (eq int " + more + " (const int 0)))");
  c.line("(if " + done + " (then (goto " + l_fend + ")))");
  const std::string argv = c.fresh(), ret = c.fresh(), st6 = c.fresh(), st7 = c.fresh();
  c.line("(let " + argv + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 3) + "))");
  c.line("(let " + ret + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  c.line("(let " + st6 + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  c.line("(let " + st7 + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 7) + "))");
  const std::string ask = "(eval (call void &\"mrbbc_fret_ask\"))";
  if (b.fpin) {
    c.line("(if " + acc.flag + " (then (eval (call void &\"mrbbc_fret_ask_fpin\" " + acc.d + "))) (else " + ask + "))");
  } else {
    c.line(ask);
  }
  c.line("(eval (call void &\"mrb_b" + num(number_of(sh.block_ids, *s.body, "block")) + "\" " + ret + " " + argv + " " + argc +
         " $\"frame\" " + home + " " + disp + "))");
  const std::string pend = c.fresh(), go = c.fresh();
  c.line("(let " + pend + " int (call int &\"mrbbc_unwinding\"))");
  c.line("(let " + go + " bool (eq int " + pend + " (const int 0)))");
  c.line("(if " + go + " (then) (else (goto " + l_fend + ")))");
  const Unboxed g = emit_fret_got(c);
  if (map) {
    c.line("(if " + g.flag + " (then (eval (call void &\"mrbbc_it_push_flt\" " + st + " " + g.d + ")) (goto " + l_f + ")))");
    c.line("(eval (call void &\"mrbbc_it_push\" " + st + "))");
    c.line("(goto " + l_loop + ")");
  } else if (inject) {
    c.line("(if " + g.flag + " (then (set " + acc.d + " " + g.d + ") (set " + acc.flag + " (const bool 1)) (goto " + l_f + ")))");
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");  // (st[7] = st[6])
    c.line("(goto " + l_loop + ")");
  } else {
    // sum: acc + the Float, or the Integer or Float total so far (st[7]) + the Float, as Integer#+ and Float#+ give it
    c.line("(if " + g.flag + " (then");
    const std::string sum = c.fresh();
    c.line("(if " + acc.flag + " (then (let " + sum + " double (fadd double " + acc.d + " " + g.d + ")) (set " + acc.d + " " + sum +
           ") (goto " + l_f + ")))");
    const std::string x = c.fresh(), ok = c.fresh(), first = c.fresh();
    c.line("(let " + x + " double (i2f double (const " + wty() + " 0)))");
    c.line("(let " + ok + " bool (const bool 0))");
    flt_operand(c, st7, x, ok);
    c.line("(if " + ok + " (then (let " + first + " double (fadd double " + x + " " + g.d + ")) (set " + acc.d + " " + first +
           ") (set " + acc.flag + " (const bool 1)) (goto " + l_f + ")))");
    c.line("(eval (call void &\"mrbbc_flt_box\" " + st6 + " " + g.d + "))))");
    c.line("(if " + acc.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + st7 + " " + acc.d + "))))");
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");
    c.line("(goto " + l_loop + ")");
  }
  c.line("(label " + l_fend + ")");
  if (!map) c.line("(if " + acc.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + st7 + " " + acc.d + "))))");
  c.line("(goto " + l_end + ")");
  (void)kind;
}

// The iterators whose loop drops the block's value: before it calls a block that may give its Float upvar (pvf_ret), the
// loop puts the word 8 in the block's ret slot (never a value; the collector skips it), which tells the block the value is
// dropped, so it need not give the local's box (which would make it an ordinary Float)
bool pvf_drops(int kind) {
  return kind == kItEach || kind == kItTimes || kind == kItUpto || kind == kItDownto || kind == kItEachWithIndex ||
         kind == kItEachWithObject || kind == kItStep1 || kind == kItStep2 || kind == kItEachPair || kind == kItEachKey ||
         kind == kItEachValue;
}

// The site's loop, then `slow` (the closure and lower_send's call) for a receiver that is not the builtin's. A break out of
// the block, and any other pending exit, leave the loop for the call's block site (emit_block_site), as they leave the
// runtime's iterator.
void emit_iter_inline(Ctx &c, Shared &sh, const IterSite &s, unsigned a, std::size_t next_pc,
                      const std::function<void()> &slow) {
  const std::string slot = "it" + std::to_string(s.block_pc), st = "$\"" + slot + "\"";
  c.add_slot(slot, kV() * kItSlots);
  const std::string kind = "(const int " + num(s.kind | (s.pairs2 ? kItPairs2 : 0)) + ")";
  const std::string args = s.nargs != 0 ? c.reg(a + 1) : c.reg(a);
  const std::string l_slow = done_label(c), l_loop = done_label(c), l_end = done_label(c), l_site = done_label(c),
                    l_after = done_label(c);
  const std::string argc = c.fresh(), no = c.fresh();
  c.line("(let " + argc + " long (call long &\"" + (s.vext.empty() ? "mrbbc_it_begin" : "mrbbc_it_vbegin") + "\" " + st + " " +
         c.reg(a) + " " + args + " " + c.reg(0) + " " + kind + (s.vext.empty() ? "" : " " + s.vext) + "))");
  c.line("(let " + no + " bool (eq long " + argc + " (const long 0)))");
  c.line("(if " + no + " (then (goto " + l_slow + ")))");
  // the frames the closure would give the block: this frame, and the home (a method's or the main program's frame, or the
  // home of the block that runs this loop); and the disp
  const bool nested = c.kind == Kind::Block;
  const std::string home = nested ? "%4" : "$\"frame\"";
  std::string disp = "$\"frame\"";  // (not read at depth 1 and 2: iter_needs_disp)
  if (s.disp) {
    const std::string d = "itd" + std::to_string(s.block_pc);
    if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == d; }) == c.raw_slots.end())
      c.raw_slots.emplace_back(d, 8 * kMaxDepth);
    disp = "$\"" + d + "\"";
    c.line("(eval (call void &\"mrbbc_it_disp\" " + disp + " %3 %5 (const long " + num(sh.depth.at(&c.irep) - 1) + ")))");
  }
  emit_flt_iter_loop(c, sh, s, st, kind, argc, home, disp, l_loop, l_end);  // (Float block results)
  c.line("(label " + l_loop + ")");
  const std::string more = c.fresh(), done = c.fresh();
  // the step: an Array's item for the kinds that take one (mrbbc_it_ary), an Array's item or a Hash's pair or a Range's
  // Integer for each (mrbbc_it_each), the next Integer of times, upto and downto (mrbbc_it_int), and mrbbc_it_next for the
  // others
  const bool ary1 = s.kind == kItMap || s.kind == kItSelect || s.kind == kItReject || s.kind == kItSum ||
                    s.kind == kItCount || s.kind == kItAny || s.kind == kItAll;
  if (s.kind == kItTimes || s.kind == kItUpto || s.kind == kItDownto) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_int\" " + st + " " + kind + "))");
  } else if (!s.vext.empty()) {
    c.line("(let " + more + " int (call int &\"mrbbc_it_vstep\" " + st + " " + s.vext + "))");  // (vrest_iter_site)
  } else {
    const std::string step = ary1 ? "mrbbc_it_ary" : s.kind == kItEach ? "mrbbc_it_each" : "mrbbc_it_next";
    c.line("(let " + more + " int (call int &\"" + step + "\" " + st + "))");
  }
  c.line("(let " + done + " bool (eq int " + more + " (const int 0)))");
  c.line("(if " + done + " (then (goto " + l_end + ")))");
  const std::string argv = c.fresh(), ret = c.fresh();
  c.line("(let " + argv + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 3) + "))");
  c.line("(let " + ret + " (ptr unsigned_char) (offset " + st + " " + num(kV() * 6) + "))");
  if (pvf_ret(sh, *s.body) && pvf_drops(s.kind)) c.line("(store " + wty() + " " + ret + " " + wconst(8) + ")");  // (Float upvars)
  c.line("(eval (call void &\"mrb_b" + num(number_of(sh.block_ids, *s.body, "block")) + "\" " + ret + " " + argv + " " + argc +
         " $\"frame\" " + home + " " + disp + "))");
  const std::string pend = c.fresh(), go = c.fresh();
  c.line("(let " + pend + " int (call int &\"mrbbc_unwinding\"))");
  c.line("(let " + go + " bool (eq int " + pend + " (const int 0)))");
  c.line("(if " + go + " (then) (else (goto " + l_end + ")))");
  if (s.kind == kItMap) {
    c.line("(eval (call void &\"mrbbc_it_push\" " + st + "))");
  } else if (s.kind == kItAny || s.kind == kItAll) {
    const std::string stop = c.fresh(), out = c.fresh();
    c.line("(let " + stop + " int (call int &\"mrbbc_it_post\" " + st + "))");
    c.line("(let " + out + " bool (eq int " + stop + " (const int 0)))");
    c.line("(if " + out + " (then) (else (goto " + l_end + ")))");
  } else if (s.kind == kItSelect || s.kind == kItReject || s.kind == kItInjectInit || s.kind == kItInject ||
             s.kind == kItSum || s.kind == kItCount) {
    c.line("(let " + c.fresh() + " int (call int &\"mrbbc_it_post\" " + st + "))");
  }
  c.line("(goto " + l_loop + ")");
  c.line("(label " + l_end + ")");
  c.line("(eval (call void &\"mrbbc_it_end\" " + c.reg(a) + " " + st + "))");
  const std::string vmake = s.vext.empty() ? std::string()
                                           : "(eval (call void &\"mrbbc_vrest_make\" " + c.reg(a) + " " + s.vrest + " " + s.vext + "))";
  if (s.vval) c.line(vmake);  // each's value, the receiver: the Array (vrest_iter_site)
  c.line("(goto " + l_site + ")");
  c.line("(label " + l_slow + ")");
  if (!vmake.empty()) c.line(vmake);
  slow();
  c.line("(goto " + l_after + ")");
  c.line("(label " + l_site + ")");
  emit_block_site(c, c.reg(a), next_pc);
  c.line("(label " + l_after + ")");
}

// The slow path's closure: the BLOCK the site left out (the OP_BLOCK case of lower_irep: mrbbc_block for a block a method or
// the main program makes, mrbbc_block_nested for one a block makes).
void emit_iter_closure(Ctx &c, Shared &sh, const IterSite &s, unsigned dst) {
  const std::string clo = "clo" + std::to_string(s.block_pc);
  c.add_slot(clo, kV());
  const std::string id = num(number_of(sh.block_ids, *s.body, "block"));
  if (c.kind == Kind::Block) {
    const std::string nd = num(sh.depth.at(&c.irep) - 1);
    c.line("(eval (call void &\"mrbbc_block_nested\" " + c.reg(dst) + " $\"" + clo + "\" (const long " + id + ") " + c.reg(0) +
           " $\"frame\" %4 %3 %5 (const long " + nd + ")))");
    if (c.heap) c.line("(eval (call void &\"mrbbc_clo_own_nested\" " + c.reg(dst) + " (const long " + nd + ")))");
    if (s.open)  // (map frames of blocks: its frame, home and disp, nd + 1 frames)
      c.line("(eval (call void &\"mrbbc_clo_open_nested\" " + c.reg(dst) + " " + c.reg(dst - s.nargs - 1) + " (const long " +
             num(sh.depth.at(&c.irep)) + ")))");
    return;
  }
  c.line("(eval (call void &\"mrbbc_block\" " + c.reg(dst) + " $\"" + clo + "\" (const long " + id + ") " + c.reg(0) +
         " $\"frame\" $\"frame\"))");
  if (c.heap) c.line("(eval (call void &\"mrbbc_clo_own_top\" " + c.reg(dst) + "))");
  if (s.open) c.line("(eval (call void &\"mrbbc_clo_open\" " + c.reg(dst) + " " + c.reg(dst - s.nargs - 1) + "))");
}

// Map frames of blocks on the stack (docs/notes/mrbbc-pathb.md, "Map frames of blocks and of protected bodies"): a block's
// frame may be opened as a method's is (iter_open_frame) when the block is made in a method or the main program at any depth
// (not in a class body, whose frame never closes; lambdas and define_method bodies have no sites). A closure the block's
// map, select or reject site opens refers to the block's frame, its home and its disp, the frames of its lexical
// ancestors: mrbbc_clo_open_nested lists it on the record of each of those frames that is on the stack, and takes the
// owner of each that is on the heap. So each ancestor whose frame is on the stack closes it when it goes
// (iter_open_below: mrbbc_gc_leave_open).
bool iter_open_chain(const Shared &sh, const mrb::Irep &irep) {
  return sh.block_ids.count(&irep) != 0 && (sh.block_method.count(&irep) != 0 || sh.main_blocks.count(&irep) != 0);
}
// Whether a block may open a closure on its frame (the static half of iter_open_frame): a map, select or reject site of the
// block whose own block makes no closure. Every BLOCK of the block being a site is checked by iter_open_frame.
bool iter_open_block(const Shared &sh, const mrb::Irep &body) {
  if (!iter_open_chain(sh, body)) return false;
  for (const auto &e : iter_inline_sites(sh, body, mrb::decode_iseq(body), Kind::Block)) {
    const int kind = e.second.kind;
    if ((kind == kItMap || kind == kItSelect || kind == kItReject) && !makes_frame_closure(*e.second.body)) return true;
  }
  return false;
}
// Whether iter_open_frame keeps a block's frame on the stack: every closure it makes is a site's block, and some are the
// opened blocks of map, select or reject sites, which make no closure. Such a block may be run directly (iter_block_ok).
bool iter_open_whole(const Shared &sh, const mrb::Irep &body) {
  if (!iter_open_block(sh, body)) return false;
  std::map<std::size_t, const IterSite *> at;
  const std::map<std::size_t, IterSite> sites = iter_inline_sites(sh, body, mrb::decode_iseq(body), Kind::Block);
  for (const auto &e : sites) at[e.second.block_pc] = &e.second;
  for (const mrb::Insn &in : mrb::decode_iseq(body)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(body, in.args[1], in.pc))) continue;
    const auto k = at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == at.end()) return false;
    const int kind = k->second->kind;
    if ((kind == kItMap || kind == kItSelect || kind == kItReject) && makes_frame_closure(*k->second->body)) return false;
  }
  return true;
}
// Whether a block below irep (at any depth) may open a closure that refers to irep's frame (iter_open_block): irep's exit
// then closes its frame (mrbbc_gc_leave_open), which costs nothing when nothing was opened.
bool iter_open_below(const Shared &sh, const mrb::Irep &irep) {
  for (const mrb::Irep &child : irep.reps) {
    if (iter_open_block(sh, child) || iter_open_below(sh, child)) return true;
  }
  return false;
}

// A method's or the main program's frame stays on the stack also when some of its closures are the blocks of map, select or
// reject sites, whose other path may keep the block (a Lazy's map keeps it in the Enumerator; an object's Enumerable map
// gives it to the program's each). Every closure is still an iter_inline site's block; such a block makes no closure of its own
// (its closure's frames are then this frame alone: its frame and its home, a block at depth 1), and the function has no
// catch table (no region has a record of the same frame). The other path opens the closure (mrbbc_clo_open) when the
// receiver is not an Array, a Hash, a Range or another value whose builtin keeps no block: the frame's record lists it, and
// when the frame goes (mrbbc_gc_leave_open, or a raise past it) the frame is copied to the heap and the closures it lists
// take the copy, as Lua closes its upvalues. Until then the closure reads and writes the frame itself, as the code does.
bool iter_open_frame(Ctx &c, const mrb::Irep &irep, std::map<std::size_t, IterSite> &sites) {
  if (c.kind != Kind::Method && c.kind != Kind::Main && !(c.kind == Kind::Block && iter_open_chain(c.sh, irep))) return false;
  std::map<std::size_t, IterSite *> at;
  for (auto &e : sites) at[e.second.block_pc] = &e.second;
  std::vector<IterSite *> open;
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    if (in.op != mrb::OP_BLOCK && in.op != mrb::OP_LAMBDA) continue;
    if (in.op == mrb::OP_LAMBDA && lambda_is_strict(child_at(irep, in.args[1], in.pc))) continue;
    const auto k = at.find(in.pc);
    if (in.op != mrb::OP_BLOCK || k == at.end()) return false;
    const int kind = k->second->kind;
    if (kind != kItMap && kind != kItSelect && kind != kItReject) continue;
    if (makes_frame_closure(*k->second->body)) return false;
    open.push_back(k->second);
  }
  if (open.empty()) return false;
  for (IterSite *s : open) s->open = true;
  c.open_frame = true;
  return true;
}

// Lowers one irep to the function `fname` and appends it to sh.functions.
// Register facts, the static counterpart of the register information (reginfo) that miura1729/mruby's JIT keeps while it
// compiles a trace: there each VM register records its type and, for a LOADI, its constant (constp, MRBJIT_REG_IMMIDATE),
// so a later type guard on it is left out (gen_type_guard returns early) and an operator takes the constant as an
// immediate; and a comparison followed by JMPIF or JMPNOT branches on the flags without making a boolean
// (ent_jmpif_inline). Ahead of time there is no interpreter to exit to when a guess fails, so only what holds on every
// path is used:
//
// - KnownInts: the registers that hold a small integer constant before an instruction. A LOADI gives one, a MOVE copies
//   it, any other instruction that writes a register forgets it; an instruction that may run program code (a send, an
//   operator whose operand is an object, a yield) forgets all of them, since a block can set a local of this frame
//   (SETUPVAR). Facts flow only along straight-line code: a pc that something jumps to (Landing) starts with none.
// - Fused: a comparison (EQ, LT, LE, GT, GE) whose result register a JMPIF or JMPNOT right after it tests. The comparison
//   sets a bool register on both of its paths (its integer result, or the truth of the value the runtime stored) and the
//   jump tests that, instead of loading the value back and testing it. The value is still stored, for later reads.
//
// tests/mrbbc/lower/reginfo_*.rb check both against the reference interpreter.

// The pcs control can reach other than from the instruction before: jump targets, the handlers of the catch table, the
// entries ENTER picks for the optional parameters (the JMPs after it, and the instruction past them), and every pc of an
// EXT-widened instruction's prefix.
std::set<std::size_t> landing_pcs(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  std::set<std::size_t> out;
  for (const mrb::Catch &h : irep.catches) {
    out.insert(h.target);
    out.insert(h.begin);
    out.insert(h.end);
  }
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    switch (in.op) {
      case mrb::OP_JMP: case mrb::OP_JMPUW: out.insert(jump_target(in, s16(in.args.at(0)))); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: out.insert(jump_target(in, s16(in.args.at(1)))); break;
      case mrb::OP_ENTER:
        for (std::size_t j = i + 1; j < insns.size(); ++j) {
          out.insert(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      default: break;
    }
  }
  return out;
}

// The small integer constant a LOADI instruction gives, if it is one the layout holds unboxed.
bool loadi_value(const mrb::Insn &in, long long &v) {
  const std::vector<std::uint32_t> &x = in.args;
  switch (in.op) {
    case mrb::OP_LOADI__1: v = -1; break;
    case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
    case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
      v = in.op - mrb::OP_LOADI_0; break;
    case mrb::OP_LOADI8: v = x.at(1); break;
    case mrb::OP_LOADINEG: v = -static_cast<long long>(x.at(1)); break;
    case mrb::OP_LOADI16: v = s16(x.at(1)); break;
    case mrb::OP_LOADI32: v = static_cast<std::int32_t>((x.at(1) << 16) + x.at(2)); break;
    default: return false;
  }
  return !word_layout() || (small_min() <= v && v <= small_max());
}

// KnownInts (above): for each instruction index, the registers with a known small integer before it runs.
using KnownInts = std::vector<std::map<std::uint32_t, long long>>;
KnownInts known_ints(const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing) {
  KnownInts out(insns.size());
  std::map<std::uint32_t, long long> cur;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (landing.count(in.pc) != 0) cur.clear();
    out[i] = cur;
    if (ext_prefix(in)) continue;  // the widened instruction follows, with its own operands
    long long v = 0;
    if (loadi_value(in, v)) {
      cur[in.args.at(0)] = v;
    } else if (in.op == mrb::OP_MOVE) {
      const auto it = cur.find(in.args.at(1));
      if (it != cur.end()) cur[in.args.at(0)] = it->second;
      else cur.erase(in.args.at(0));
    } else if (in.op == mrb::OP_NOP) {
    } else if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE ||
               in.op == mrb::OP_LOADSELF || in.op == mrb::OP_LOADSYM || in.op == mrb::OP_LOADL ||
               in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING) {
      cur.erase(in.args.at(0));  // runs no program code: only the written register changes
    } else {
      cur.clear();
    }
  }
  return out;
}

// Type facts: for each instruction index, the registers whose kind of value (TyK: a small integer, an Integer, a Float) is
// proved before it runs, on every path that reaches it. A forward dataflow over the function's bytecode, to a fixpoint:
// facts flow along fallthroughs and jumps, and meet at a join (a small integer and an Integer give an Integer; any other
// two different kinds give nothing). The operators (emit_int_op, emit_flt_op) leave out the tag tests the facts decide.
//
// The sources, each sound on its own:
// - LOADI* (a small integer, or an Integer outside the layout's small range), LOADL of an Integer (small or not) or of a
//   Float, and MOVE, which copies the fact.
// - + - * / of two operands with facts: a Float with a Float or an Integer (either side) gives a Float, an Integer with an
//   Integer an Integer (a boxed one or a Bignum when it overflows, never a Float; / floors). Both are the runtime's own
//   operators (mrbbc_binop, its inline paths), which a top-level def does not shadow and the lowering applies to every
//   such pair. When the build has no Complex (mruby-complex taken out: no_complex), a Float on the left with anything
//   gives a Float too (Float#+ and the others give a Float or raise); with Complex a Complex operand gives a Complex.
// - Not a passed guard: after `x + y` the fast path knows x was an integer, but the runtime's path joins it there, so on
//   that join nothing is known of x. Keeping the fact would need the code after the operator twice.
//
// What forgets them:
// - An instruction writes its destination: a send (SEND, SSEND, their 0 and B forms, GETIDX, SETIDX) every register from
//   its first on; one this does not model every register.
// - Program code may run (a send, an operator whose operands are not proved numbers, a constant or class variable read,
//   STRCAT's to_s): it can call a block of this frame, which sets the frame's registers its SETUPVARs name (captured,
//   from every block nested in this irep, at any level).
// - Something lands where the bytecode shows no edge: a catch handler and the begin and end of its range, an entry ENTER
//   picks, a JMPUW target (the ensure clause runs on the way), and a jump into or out of a protected range (an ensure
//   clause may run on the way, see pend_targets). These start with nothing proved, as does the function's entry.
using TypeFacts = std::vector<std::map<std::uint32_t, int>>;
// Loops versioned on their operands' types (ver_loops, below): what type_facts takes of them. seeds: the first instruction
// of a loop's copy, entered only from the guard before the loop, with the facts the guard tested (and those before the
// loop); exits: the + - * of a copy (ADD, SUB, MUL, ADDI, SUBI, ADDILV, SUBILV) whose slow path leaves the copy for the
// original loop (lower_irep emits the jump when both operands are proved small integers), so that on the path that stays
// their result is a small integer.
struct VerFacts {
  std::map<std::size_t, std::map<std::uint32_t, int>> seeds;
  std::set<std::size_t> exits;
};
// seed: the facts of the parameters after the ENTER of a body with required parameters only (a specialized entry, spec_call):
// that ENTER's next instruction is then reached from it alone.
TypeFacts type_facts(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool no_complex,
                     const VerFacts *ver = nullptr, const std::map<std::uint32_t, int> *seed = nullptr) {
  using Facts = std::map<std::uint32_t, int>;
  const std::size_t n = insns.size();
  TypeFacts out(n);
  if (n == 0) return out;
  std::map<std::size_t, std::size_t> index;
  for (std::size_t i = 0; i < n; ++i) index[insns[i].pc] = i;
  // the registers a nested block may set (SETUPVAR's register, of any level)
  std::set<std::uint32_t> captured;
  std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &child : ir.reps) {
      for (const mrb::Insn &in : mrb::decode_iseq(child)) {
        if (in.op == mrb::OP_SETUPVAR) captured.insert(in.args.at(1));
      }
      scan(child);
    }
  };
  scan(irep);
  // the pcs that start with nothing proved
  std::set<std::size_t> top;
  for (const mrb::Catch &h : irep.catches) {
    top.insert(h.target);
    top.insert(h.begin);
    top.insert(h.end);
  }
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_JMPUW) top.insert(jump_target(in, s16(in.args.at(0))));
    if (in.op == mrb::OP_ENTER && seed == nullptr) {
      for (std::size_t j = i + 1; j < n; ++j) {
        top.insert(insns[j].pc);
        if (insns[j].op != mrb::OP_JMP) break;
      }
    }
  }
  // the catch ranges a pc is in: an edge between pcs of different ranges starts its target with nothing proved
  auto ranges = [&](std::size_t pc) {
    std::vector<std::size_t> r;
    for (std::size_t k = 0; k < irep.catches.size(); ++k) {
      if (irep.catches[k].begin <= pc && pc < irep.catches[k].end) r.push_back(k);
    }
    return r;
  };
  auto join = [](int a, int b) {
    if (a == b) return a;
    if ((a == kTySmall && b == kTyInt) || (a == kTyInt && b == kTySmall)) return static_cast<int>(kTyInt);
    return static_cast<int>(kTyNone);
  };
  auto kind_of = [](const Facts &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  // the kind of A OP B for + - * / (kTyNone: nothing proved)
  auto arith = [&](int A, int B) {
    if (A == kTyFlt && (ty_num(B) || no_complex)) return static_cast<int>(kTyFlt);
    if (B == kTyFlt && ty_num(A)) return static_cast<int>(kTyFlt);
    if (ty_num(A) && ty_num(B)) return static_cast<int>(kTyInt);
    return static_cast<int>(kTyNone);
  };
  auto small = [](long long v) { return !word_layout() || (small_min() <= v && v <= small_max()); };
  std::vector<bool> reached(n, false), forced(n, false);
  std::vector<Facts> in_facts(n);
  // the entries: the first instruction and every pc that starts with nothing proved (a handler, an entry ENTER picks),
  // so that what follows them is joined in even where no modeled edge reaches them
  std::vector<std::size_t> work = {0};
  reached[0] = true;
  for (std::size_t i = 0; i < n; ++i) {
    forced[i] = top.count(insns[i].pc) != 0;
    if (forced[i] && !reached[i]) {
      reached[i] = true;
      work.push_back(i);
    }
  }
  if (ver != nullptr) {
    for (const auto &e : ver->seeds) {
      if (e.first >= n || reached[e.first]) continue;
      reached[e.first] = true;
      in_facts[e.first] = e.second;
      work.push_back(e.first);
    }
  }
  // a + - * of a versioned loop's copy whose slow path leaves the copy: two small integers give one where it stays
  auto stays_small = [&](std::size_t i, int A, int B) {
    return ver != nullptr && A == kTySmall && B == kTySmall && ver->exits.count(i) != 0;
  };
  auto merge = [&](std::size_t from_pc, std::size_t to_pc, const Facts &f) {
    const auto it = index.find(to_pc);
    if (it == index.end()) return;
    const std::size_t j = it->second;
    const bool force = forced[j] || ranges(from_pc) != ranges(to_pc);
    if (!reached[j]) {
      reached[j] = true;
      if (!force) in_facts[j] = f;
      work.push_back(j);
      return;
    }
    Facts joined;
    if (!force) {
      for (const auto &e : in_facts[j]) {
        const int k = join(e.second, kind_of(f, e.first));
        if (k != kTyNone) joined[e.first] = k;
      }
    }
    if (joined != in_facts[j]) {
      in_facts[j] = std::move(joined);
      work.push_back(j);
    }
  };
  while (!work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    const mrb::Insn &in = insns[i];
    Facts f = in_facts[i];
    const std::uint32_t a = in.args.empty() ? 0 : in.args[0];
    auto forget_captured = [&] {
      for (std::uint32_t r : captured) f.erase(r);
    };
    auto forget_from = [&](std::uint32_t r0) {
      f.erase(f.lower_bound(r0), f.end());
    };
    long long v = 0;
    bool ends = false;
    if (ext_prefix(in)) {
    } else if (loadi_value(in, v)) {
      f[a] = kTySmall;
    } else if (in.op == mrb::OP_LOADI8 || in.op == mrb::OP_LOADINEG || in.op == mrb::OP_LOADI16 ||
               in.op == mrb::OP_LOADI32) {
      f[a] = kTyInt;  // outside the layout's small range
    } else if (in.op == mrb::OP_LOADL) {
      f.erase(a);
      if (in.args.at(1) < irep.pool.size()) {
        const mrb::Pool &k = irep.pool[in.args.at(1)];
        if (k.kind == mrb::Pool::Kind::Float) f[a] = kTyFlt;
        else if (k.kind == mrb::Pool::Kind::Int) f[a] = small(k.i) ? kTySmall : kTyInt;
        else if (k.kind == mrb::Pool::Kind::BigInt) f[a] = kTyInt;
      }
    } else if (in.op == mrb::OP_MOVE) {
      const int k = kind_of(f, in.args.at(1));
      if (k != kTyNone) f[a] = k;
      else f.erase(a);
    } else if (in.op == mrb::OP_LOADNIL || in.op == mrb::OP_LOADTRUE || in.op == mrb::OP_LOADFALSE ||
               in.op == mrb::OP_LOADSELF || in.op == mrb::OP_LOADSYM || in.op == mrb::OP_STRING ||
               in.op == mrb::OP_FSTRING || in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_GETIV || in.op == mrb::OP_GETGV ||
               in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      f.erase(a);  // runs no program code: only the written register changes
    } else if (in.op == mrb::OP_NOP || in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW || in.op == mrb::OP_JMPIF ||
               in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL || in.op == mrb::OP_SETIV || in.op == mrb::OP_SETGV ||
               in.op == mrb::OP_SETUPVAR) {
    } else if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV ||
               in.op == mrb::OP_EQ || in.op == mrb::OP_LT || in.op == mrb::OP_LE || in.op == mrb::OP_GT ||
               in.op == mrb::OP_GE) {
      const int A = kind_of(f, a), B = kind_of(f, a + 1);
      if (!ty_num(A) || !ty_num(B)) forget_captured();
      const bool math = in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV;
      const int r = stays_small(i, A, B) ? kTySmall : math ? arith(A, B) : kTyNone;
      if (r != kTyNone) f[a] = r;
      else f.erase(a);
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
      const int A = kind_of(f, a);
      if (!ty_num(A)) forget_captured();
      if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) f.erase(in.args.at(1));
      const int r = stays_small(i, A, kTySmall) ? kTySmall : arith(A, kTySmall);
      if (r != kTyNone) f[a] = r;
      else f.erase(a);
    } else if (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB || in.op == mrb::OP_SSEND ||
               in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB || in.op == mrb::OP_GETIDX || in.op == mrb::OP_SETIDX) {
      forget_captured();
      forget_from(a);
    } else if (in.op == mrb::OP_STRCAT || in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST ||
               in.op == mrb::OP_GETCV || in.op == mrb::OP_GETSV) {
      forget_captured();
      f.erase(a);
    } else if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_RETSELF ||
               in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE ||
               in.op == mrb::OP_BREAK || in.op == mrb::OP_STOP) {
      ends = true;
    } else if (in.op == mrb::OP_ENTER && seed != nullptr && i == 0) {
      f = *seed;
    } else {
      f.clear();
    }
    if (ends) continue;
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
      merge(in.pc, jump_target(in, s16(in.args.at(0))), f);
      continue;
    }
    if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) {
      merge(in.pc, jump_target(in, s16(in.args.at(1))), f);
    }
    if (i + 1 < n) merge(in.pc, insns[i + 1].pc, f);
  }
  for (std::size_t i = 0; i < n; ++i) {
    if (reached[i] && !forced[i]) out[i] = in_facts[i];
  }
  return out;
}

bool comparison_op(int op) {
  return op == mrb::OP_EQ || op == mrb::OP_LT || op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE;
}

// Multiple values returned without an array: a method body whose every return gives a new literal array of the same n
// values (n from 2 to 16), `def pair(a, b) = [a + b, a - b]`: each RETURN (or RETURN_BLK) of R[r] comes right after the
// ARRAY or ARRAY2 that writes R[r], and no jump lands on the RETURN; the body has no other return (RETNIL, RETSELF, ...),
// no catch table and no block (no break or return from a block ends it). Returns n, or 0 for any other body.
//
// A self call of the method whose value is only destructured right after (`s, d = pair(i, 3)`: SSEND a, then AREF of R[a]
// for 0 .. n-1, and R[a] .. R[a+n-1] written before they are read) asks for the values in place of the array: the branch
// that calls the body's function (emit_method_branches) asks first (mrbbc_mret_ask), and the function takes the request on entry (mrbbc_mret_take)
// (root_frame). The function's ARRAY before a return then writes items 1 .. n-1 to the caller's registers after ret
// (R[a+1] ...) and leaves item 0 in R[r], which the return gives (R[a]); without the request it makes the array. Any other
// method the call finds (one defined later, a method_missing, a native one) gives a value, which mrbbc_aref_spread
// destructures into R[a] .. R[a+n-1] as the AREFs would; the AREFs copy from there.
unsigned multi_ret(Shared &sh, const mrb::Irep &body) {
  auto it = sh.multi_ret.find(&body);
  if (it != sh.multi_ret.end()) return it->second;
  unsigned n = 0;
  bool ok = body.catches.empty() && body.reps.empty() && sh.pruned.count(&body) == 0;
  if (ok) {
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
    const std::set<std::size_t> landing = landing_pcs(body, insns);
    for (std::size_t i = 0; ok && i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      switch (in.op) {
        case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: {
          const mrb::Insn *a = i > 0 ? &insns[i - 1] : nullptr;
          unsigned m = 0;
          if (a != nullptr && a->op == mrb::OP_ARRAY && a->args.at(0) == in.args.at(0)) m = a->args.at(1);
          if (a != nullptr && a->op == mrb::OP_ARRAY2 && a->args.at(0) == in.args.at(0)) m = a->args.at(2);
          if (m < 2 || m > 16 || landing.count(in.pc) != 0 || (n != 0 && m != n)) ok = false;
          n = m;
          break;
        }
        case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE: case mrb::OP_BREAK:
        case mrb::OP_STOP:
          ok = false;
          break;
        default:
          break;
      }
    }
  }
  if (!ok) n = 0;
  sh.multi_ret[&body] = n;
  return n;
}

// Live roots (docs/notes/mrbbc-pathb.md, "Live roots"; MMC's gctab): the collector marks every register of every frame, so a
// register whose value the function never reads again keeps that value alive until the register is written. The lowering
// stores nil into such dead registers at a few points of the control flow, so a collection after them does not keep their
// objects. A store needs only that the register is dead where it is made: liveness (below) is computed over the bytecode
// CFG with each opcode's reads (RegUse; an opcode it does not model reads every register), so a dead register is never
// read again before it is written, on any path. Where the stores go (LiveClears) is a matter of cost, not of soundness.
bool g_live_roots = true;

// The registers an instruction reads (use) and writes (def; a subset is enough, a missed write only keeps a register live
// longer), and whether it may put an object into def (ptr; the loads of immediates, the comparisons and ADDI/SUBI do not).
// all: it reads every register (an opcode this table does not model).
struct RegUse {
  std::vector<unsigned> use, def;
  bool all = false, ptr = true;
};

RegUse reg_use(const mrb::Insn &in) {
  RegUse u;
  const std::vector<std::uint32_t> &x = in.args;
  auto range = [&](unsigned lo, unsigned hi) {
    for (unsigned r = lo; r <= hi; ++r) u.use.push_back(r);
  };
  // a call: the receiver, the arguments (n = 15: one splat array), the keyword pairs (k = 15: one hash) and the block register
  // (block_reg; a call without a block reads it too, to be safe)
  auto call = [&](unsigned a, unsigned c) {
    const unsigned n = c & 0x0f, k = c >> 4;
    range(a, a + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1);
    u.def.push_back(a);
  };
  switch (in.op) {
    case mrb::OP_NOP: case mrb::OP_ENTER: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_JMP:
    case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
      break;
    case mrb::OP_MOVE: u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
    case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI8:
    case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL:
    case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_LOADSELF: u.use.push_back(0); u.def.push_back(x[0]); break;
    case mrb::OP_LOADL: case mrb::OP_GETGV: case mrb::OP_GETSV: case mrb::OP_GETIV: case mrb::OP_GETCV: case mrb::OP_GETCONST:
    case mrb::OP_GETUPVAR: case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_LAMBDA:
    case mrb::OP_BLOCK: case mrb::OP_METHOD: case mrb::OP_OCLASS: case mrb::OP_TCLASS:
      u.use.push_back(0);  // self, the receiver of an ivar or the self of a block
      u.def.push_back(x[0]);
      break;
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
    case mrb::OP_SETUPVAR: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: case mrb::OP_RETURN:
    case mrb::OP_RETURN_BLK: case mrb::OP_BREAK: case mrb::OP_MATCHERR:
      u.use.push_back(0);
      u.use.push_back(x[0]);
      break;
    case mrb::OP_RETSELF: u.use.push_back(0); break;
    case mrb::OP_GETMCNST: case mrb::OP_INTERN: case mrb::OP_ARYSPLAT: case mrb::OP_SCLASS: case mrb::OP_MODULE:
    case mrb::OP_EXEC:
      u.use.push_back(0);
      u.use.push_back(x[0]);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_SETMCNST: range(x[0], x[0] + 1); break;
    case mrb::OP_GETIDX: case mrb::OP_ARYCAT: case mrb::OP_HASHCAT: case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC:
    case mrb::OP_CLASS: case mrb::OP_DEF:
      u.use.push_back(0);
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      range(x[0], x[0] + 1);
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_ADDI: case mrb::OP_SUBI:
      u.use.push_back(x[0]);
      u.def.push_back(x[0]);
      u.ptr = false;
      break;
    case mrb::OP_ADDILV: case mrb::OP_SUBILV:  // b and b+1: the working space of the method call
      u.use.push_back(x[0]);
      range(x[1], x[1] + 1);
      u.def.push_back(x[0]);
      break;
    case mrb::OP_GETIDX0: range(x[0], x[0] + 1); u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_SETIDX: range(x[0], x[0] + 2); break;
    case mrb::OP_ARRAY: range(x[0], x[0] + x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_ARRAY2: u.use.push_back(x[0]); range(x[1], x[1] + x[2]); u.def.push_back(x[0]); break;
    case mrb::OP_ARYPUSH: range(x[0], x[0] + x[1]); break;
    case mrb::OP_AREF: u.use.push_back(x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_ASET: u.use.push_back(x[0]); u.use.push_back(x[1]); break;
    case mrb::OP_APOST: range(x[0], x[0] + x[2]); break;
    case mrb::OP_STRCAT: range(x[0], x[0] + 1); break;
    case mrb::OP_HASH: range(x[0], x[0] + 2 * x[1]); u.def.push_back(x[0]); break;
    case mrb::OP_HASHADD: range(x[0], x[0] + 2 * x[1] + 1); break;
    case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB:
      u.use.push_back(0);
      call(x[0], x[2]);
      break;
    case mrb::OP_SEND0: case mrb::OP_SSEND0:
      u.use.push_back(0);
      call(x[0], 0);
      break;
    case mrb::OP_SUPER:
      u.use.push_back(0);
      call(x[0], x[1]);
      break;
    case mrb::OP_BLKCALL:
      range(x[0], x[0] + x[1] + 1);
      u.def.push_back(x[0]);
      break;
    default:  // ARGARY, BLKPUSH, KARG, KEY_P, KEYEND, CALL, the catch opcodes, TDEF, SDEF, ALIAS, UNDEF, DEBUG, ERR, STOP, ...
      u.all = true;
      break;
  }
  return u;
}

// Loops versioned on their operands' types (docs/notes/mrbbc-pathb.md, "Loops versioned on their operands' types"; MMC's
// branch refinement, the JIT's guards made once per loop entry). The type facts of a loop whose operands are parameters
// (`while i < n; s += i * step; i += 1; end`) prove nothing of them, and a counter is an Integer, not a small integer,
// since its + may overflow: every operator tests its operands on every iteration. ver_loops gives such a loop two more
// copies, appended to the function's instructions past the end of the iseq (pcs from iseq.size() + 1 on): a fast one and
// a slow one. lower_irep:
// - emits a guard on the fall-through into the loop's header: when the registers of `guard` all hold small integers, it
//   jumps to the fast copy's header (a back edge or another jump to the header takes the original loop);
// - lowers the fast copy with the type facts the guard proved (type_facts' seeds), joined around the copy's back edge as
//   in any loop;
// - in the fast copy, a + - * of two proved small integers (exits) leaves the copy when its result is not one (its slow
//   path, an overflow), for the slow copy's next instruction, after boxing the Floats the fast copy's operators left
//   unboxed. On the path that stays its result is a small integer, so the counters and sums stay proved.
// - the slow copy starts with nothing proved at those entries (landing pcs: no straight-line state of the fast copy is
//   assumed there) and its back edge goes to the original header, so the original code keeps its own straight-line state
//   (its unboxed temporaries, KnownInts, Fused) untouched.
// All copies are the same bytecode: a jump of a copy to a pc outside the loop (its exit, a break) goes to the original
// code, and the facts the original code has at a pc hold of any execution of the bytecode, through a copy or not.
// A copy has the same liveness as the original, pc for pc, so the analyses that do not see the guard's edge or the
// exits' (live_clears, the liveness of the temporaries) stay right.
//
// A loop qualifies when: the layout is a word layout; the function has no catch table and ends in a return; the loop is a
// back JMP to an earlier header H (the shape of `while`; a `next` or `break` is a JMPUW, a plain jump without a catch
// table, and a JMP in the copies), innermost (no jump inside goes backward to a pc after H), of at most 48 instructions,
// all of them loads of constants, MOVE, NOP, the operators + - * / == < <= > >=, their immediate forms and the jumps
// (nothing that runs program code, so no block of the frame runs in it); the instruction before H is not a jump or a
// return. The guard's registers are those read in the loop before they are written (live at H) whose fact at H is not a
// small integer or a Float. Each is asked to be what it is when the loop is entered (the facts after the instruction
// before H: `zr = 0.0; i = 0`), and an unknown one (a parameter, a value computed from one) a small integer, or a Float
// when its value meets a Float in an operator of the body (`t = zr * zr + cr`); Float guards only where flt_inline() holds.
// They must be proved at the copy's header (the facts must survive its back edge), and each must take out a test of an
// operator; there must be two such tests at least. The guesses cost only the guard when they are wrong: the original
// loop runs.
bool g_ver_loops = true;

struct VerLoop {
  std::size_t head = 0;              // the index of the original loop's header
  std::size_t copy = 0;              // the index of the copy's header
  std::vector<std::pair<std::uint32_t, int>> guard;  // the registers tested before the loop, and for what (kTySmall, kTyFlt)
};
struct VerLoops {
  std::vector<VerLoop> loops;
  VerFacts facts;
  std::map<std::size_t, std::size_t> exit_to;  // a + - * of a copy (its index) -> the pc of the original's next instruction
  std::set<std::size_t> exit_pcs;              // those pcs: landing pcs of the original code
  const VerLoop *at_head(std::size_t idx) const {
    for (const VerLoop &l : loops) {
      if (l.head == idx) return &l;
    }
    return nullptr;
  }
};

// The opcodes a versioned loop may have (none runs program code).
bool ver_op(int op) {
  switch (op) {
    case mrb::OP_NOP: case mrb::OP_MOVE: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
    case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
    case mrb::OP_LOADI_7: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32:
    case mrb::OP_LOADL: case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
    case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV:
    case mrb::OP_SUBILV: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
      return true;
    default:
      return false;
  }
}

// The + - * whose fast path in a word layout stores a small integer and jumps past the slow path (emit_word_op).
bool ver_math(int op) {
  return op == mrb::OP_ADD || op == mrb::OP_SUB || (op == mrb::OP_MUL && !g_no_mul_inline) || op == mrb::OP_ADDI ||
         op == mrb::OP_SUBI || op == mrb::OP_ADDILV || op == mrb::OP_SUBILV;
}

// The registers an operator of a versioned loop tests (its operands; an immediate is a constant).
std::vector<std::uint32_t> ver_operands(const mrb::Insn &in) {
  switch (in.op) {
    case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
    case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
      return {in.args.at(0), in.args.at(0) + 1};
    case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
      return {in.args.at(0)};
    default:
      return {};
  }
}

// Whether the build has no Complex (mruby-complex taken out), as lower_irep's type facts ask.
bool ver_no_complex(const Shared &sh) {
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  return no_complex;
}

// Plans the versioned loops of a function and appends their copies to insns (see above).
VerLoops ver_loops(const Shared &sh, const mrb::Irep &irep, std::vector<mrb::Insn> &insns) {
  VerLoops out;
  if (!g_ver_loops || !word_layout() || !irep.catches.empty() || insns.empty()) return out;
  auto ends_op = [](int op) {
    return op == mrb::OP_RETURN || op == mrb::OP_RETURN_BLK || op == mrb::OP_RETSELF || op == mrb::OP_RETNIL ||
           op == mrb::OP_RETTRUE || op == mrb::OP_RETFALSE || op == mrb::OP_BREAK || op == mrb::OP_STOP;
  };
  if (!ends_op(insns.back().op)) return out;
  const bool no_complex = ver_no_complex(sh);
  const std::size_t n0 = insns.size();
  std::map<std::size_t, std::size_t> index;
  for (std::size_t i = 0; i < n0; ++i) index[insns[i].pc] = i;
  // a specialized entry's parameters' facts (spec_call) hold here too
  const std::map<std::uint32_t, int> *pseed = sh.spec.seed_irep == &irep ? &sh.spec.seed : nullptr;
  const TypeFacts gen = type_facts(irep, insns, no_complex, nullptr, pseed);
  auto fact = [](const std::map<std::uint32_t, int> &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  auto target_of = [](const mrb::Insn &in) {
    return jump_target(in, s16(in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW ? in.args.at(0) : in.args.at(1)));
  };
  std::size_t base = irep.iseq.size() + 1;
  for (std::size_t b = 0; b < n0; ++b) {
    const mrb::Insn &bk = insns[b];
    if (bk.op != mrb::OP_JMP) continue;
    const std::size_t hpc = target_of(bk);
    const auto hit = index.find(hpc);
    if (hpc >= bk.pc || hit == index.end()) continue;
    const std::size_t h = hit->second;
    if (h == 0 || b - h + 1 > 48) continue;
    // the loop's last back edge (a `next` jumps to the header too)
    bool last = true;
    for (std::size_t k = b + 1; k < n0; ++k) {
      if ((insns[k].op == mrb::OP_JMP || insns[k].op == mrb::OP_JMPUW) && target_of(insns[k]) == hpc) last = false;
    }
    if (!last) continue;
    const mrb::Insn &prev = insns[h - 1];
    if (is_jump_op(prev.op) || ends_op(prev.op) || prev.op == mrb::OP_ENTER || ext_prefix(prev) || prev.op == mrb::OP_ERR) continue;
    const std::size_t last_pc = bk.pc;
    bool ok = true;
    for (std::size_t k = h; ok && k <= b; ++k) {
      const mrb::Insn &in = insns[k];
      if (!ver_op(in.op) || in.ext != 0) ok = false;
      // innermost: no other loop inside
      if (ok && is_jump_op(in.op) && target_of(in) > hpc && target_of(in) <= in.pc) ok = false;
    }
    if (!ok) continue;
    // the copy, its jumps out of the loop retargeted to the original code
    const std::size_t delta = base - hpc;
    std::vector<mrb::Insn> copy;
    for (std::size_t k = h; ok && k <= b; ++k) {
      mrb::Insn d = insns[k];
      if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;  // (no catch table: the same jump)
      d.pc += delta;
      if (is_jump_op(d.op)) {
        const std::size_t t = target_of(insns[k]);
        if (t < hpc || t > last_pc) {
          const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
          if (off < -32768 || off > 32767) ok = false;
          d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
        }
      }
      copy.push_back(d);
    }
    if (!ok) continue;
    const std::size_t c0 = insns.size();  // the copy's header, once appended
    auto cidx = [&](std::size_t k) { return c0 + (k - h); };
    // the registers read in the loop before they are written, on some path from the header (paths that leave the loop
    // end there)
    std::vector<std::set<std::uint32_t>> live(b - h + 1);
    for (bool changed = true; changed;) {
      changed = false;
      for (std::size_t k = b + 1; k-- > h;) {
        const mrb::Insn &in = insns[k];
        std::set<std::uint32_t> o;
        auto from = [&](std::size_t pc) {
          if (pc < hpc || pc > last_pc) return;
          const std::set<std::uint32_t> &s = live[index.at(pc) - h];
          o.insert(s.begin(), s.end());
        };
        if (in.op != mrb::OP_JMP && k < b) from(insns[k + 1].pc);
        if (is_jump_op(in.op)) from(target_of(in));
        const RegUse u = reg_use(in);
        for (unsigned r : u.def) o.erase(r);
        o.insert(u.use.begin(), u.use.end());
        if (o != live[k - h]) {
          live[k - h] = std::move(o);
          changed = true;
        }
      }
    }
    std::vector<mrb::Insn> trial = insns;
    trial.insert(trial.end(), copy.begin(), copy.end());
    VerFacts vf = out.facts;
    for (std::size_t k = h; k <= b; ++k) {
      if (ver_math(insns[k].op)) vf.exits.insert(cidx(k));
    }
    // the operator tests the facts at the copy take out (an operand proved a small integer or a Float there, not in the
    // original), with `cand` guarded (register -> kTySmall or kTyFlt)
    TypeFacts tf;
    auto gain_of = [&](const std::map<std::uint32_t, int> &cand) {
      std::map<std::uint32_t, int> seed = gen[h];
      for (const auto &e : cand) seed[e.first] = e.second;
      vf.seeds[c0] = seed;
      tf = type_facts(irep, trial, no_complex, &vf, pseed);
      int gain = 0;
      for (std::size_t k = h; k <= b; ++k) {
        for (std::uint32_t r : ver_operands(insns[k])) {
          const int g = fact(gen[k], r), v = fact(tf[cidx(k)], r);
          if ((v == kTySmall || v == kTyFlt) && v != g) ++gain;
        }
      }
      return gain;
    };
    // what the loop is entered with, a guess for the guard's kinds (the guard tests them, so a wrong guess costs only the
    // copy): the facts before the instruction ahead of the header, with what it writes
    std::map<std::uint32_t, int> entry = gen[h - 1];
    {
      long long v = 0;
      const std::uint32_t a = prev.args.empty() ? 0 : prev.args[0];
      if (loadi_value(prev, v)) {
        entry[a] = kTySmall;
      } else if (prev.op == mrb::OP_LOADL && prev.args.at(1) < irep.pool.size() &&
                 irep.pool[prev.args.at(1)].kind == mrb::Pool::Kind::Float) {
        entry[a] = kTyFlt;
      } else if (prev.op == mrb::OP_MOVE) {
        const int k = fact(entry, prev.args.at(1));
        if (k != kTyNone) entry[a] = k;
        else entry.erase(a);
      } else if (!prev.args.empty()) {
        entry.erase(a);
      }
    }
    std::map<std::uint32_t, int> cand;
    std::set<std::uint32_t> unknown;  // no kind on entry: a small integer unless it meets Floats (below)
    for (std::uint32_t r : live[0]) {
      const int g = fact(gen[h], r), e = fact(entry, r);
      if (r == 0 || r >= irep.nregs || g == kTySmall || g == kTyFlt) continue;
      if (e == kTyFlt && !flt_inline()) continue;
      cand[r] = e == kTyFlt ? kTyFlt : kTySmall;
      if (e == kTyNone) unknown.insert(r);
    }
    // an unknown register whose value meets a Float in an operator (through MOVEs and the results of operators, along the
    // body in order) is guessed a Float
    for (bool changed = flt_inline(); changed && !unknown.empty();) {
      changed = false;
      gain_of(cand);
      std::map<std::uint32_t, std::set<std::uint32_t>> from;  // a register -> the unknown registers its value comes from
      for (std::uint32_t r : unknown) from[r].insert(r);
      for (std::size_t k = h; k <= b; ++k) {
        const mrb::Insn &in = insns[k];
        const std::vector<std::uint32_t> ops = ver_operands(in);
        if (ops.size() == 2) {
          for (int s = 0; s < 2; ++s) {
            if (fact(tf[cidx(k)], ops[s]) != kTyFlt) continue;
            for (std::uint32_t r : from[ops[1 - s]]) {
              if (cand[r] != kTyFlt) changed = true;
              cand[r] = kTyFlt;
            }
          }
        }
        std::set<std::uint32_t> got;
        for (std::uint32_t r : ops) got.insert(from[r].begin(), from[r].end());
        if (in.op == mrb::OP_MOVE) got = from[in.args.at(1)];
        const RegUse u = reg_use(in);
        for (unsigned r : u.def) from[r] = (ops.empty() && in.op != mrb::OP_MOVE) ? std::set<std::uint32_t>() : got;
      }
    }
    auto stable = [&](const std::map<std::uint32_t, int> &m) {
      for (const auto &e : m) {
        if (fact(tf[c0], e.first) != e.second) return false;
      }
      return true;
    };
    // the facts at the copy's header must survive its back edge
    for (bool changed = true; changed && !cand.empty();) {
      changed = false;
      gain_of(cand);
      for (auto it = cand.begin(); it != cand.end();) {
        if (fact(tf[c0], it->first) != it->second) {
          it = cand.erase(it);
          changed = true;
        } else {
          ++it;
        }
      }
    }
    if (cand.empty()) continue;
    // each guarded register must take out a test
    int gain = gain_of(cand);
    for (auto it = cand.begin(); it != cand.end();) {
      std::map<std::uint32_t, int> less = cand;
      less.erase(it->first);
      const int g = less.empty() ? 0 : gain_of(less);
      if (!less.empty() && stable(less) && g >= gain) {
        cand = std::move(less);
        it = cand.begin();
        gain = g;
      } else {
        ++it;
      }
    }
    gain = gain_of(cand);
    if (gain < 2) continue;
    // the slow copy, where the fast one's exits go: nothing is proved at its entries, and its back edge (or a `next`)
    // goes to the original header
    const std::size_t delta2 = copy.back().pc + copy.back().len + 1 - hpc;
    std::vector<mrb::Insn> slow;
    for (std::size_t k = h; ok && k <= b; ++k) {
      mrb::Insn d = insns[k];
      if (d.op == mrb::OP_JMPUW) d.op = mrb::OP_JMP;
      d.pc += delta2;
      if (is_jump_op(d.op)) {
        const std::size_t t = target_of(insns[k]);
        if (t <= hpc || t > last_pc) {
          const long long off = static_cast<long long>(t) - static_cast<long long>(d.pc + d.len);
          if (off < -32768 || off > 32767) ok = false;
          d.args.at(d.op == mrb::OP_JMP ? 0 : 1) = static_cast<std::uint16_t>(static_cast<std::int16_t>(off));
        }
      }
      slow.push_back(d);
    }
    if (!ok) continue;
    const std::size_t s0 = c0 + copy.size();  // the slow copy's first instruction
    // the exits that the facts keep: both operands proved small integers
    for (std::size_t k = h; k <= b; ++k) {
      if (!ver_math(insns[k].op)) continue;
      bool both = true;
      for (std::uint32_t r : ver_operands(insns[k])) both = both && fact(tf[cidx(k)], r) == kTySmall;
      if (both) {
        out.exit_to[cidx(k)] = slow[k + 1 - h].pc;
        out.exit_pcs.insert(slow[k + 1 - h].pc);
        // what holds there: the fast copy's facts before the operator, and an Integer in its result (the runtime's
        // result of two Integers)
        std::map<std::uint32_t, int> at = tf[cidx(k)];
        at[insns[k].args.at(0)] = kTyInt;
        if (insns[k].op == mrb::OP_ADDILV || insns[k].op == mrb::OP_SUBILV) at.erase(insns[k].args.at(1));
        vf.seeds[s0 + (k + 1 - h)] = std::move(at);
      } else {
        vf.exits.erase(cidx(k));
      }
    }
    out.facts = vf;
    out.loops.push_back(VerLoop{h, c0, std::vector<std::pair<std::uint32_t, int>>(cand.begin(), cand.end())});
    insns = std::move(trial);
    insns.insert(insns.end(), slow.begin(), slow.end());
    base = slow.back().pc + slow.back().len + 1;
  }
  return out;
}

// The guard before a versioned loop (ver_loops): to the fast copy's header when each register holds what the guard asks
// (a small integer: the low bit of its word; a Float: word_flt's test). flags: the registers that are unboxed Float locals
// (lower_irep's flt_local), whose flag says their Float is in a double, the slot keeping an older value.
void emit_ver_guard(Ctx &c, const VerLoop &l, std::size_t copy_pc, const std::map<std::uint32_t, std::string> &flags) {
  const std::string ok = c.fresh();
  c.line("(let " + ok + " bool (const bool 1))");
  for (const auto &g : l.guard) {
    const auto f = flags.find(g.first);
    const std::string addr = c.reg(g.first);
    if (g.second == kTySmall) {
      if (f != flags.end()) c.line("(if " + f->second + " (then (set " + ok + " (const bool 0))))");
      c.line("(if " + word_is_int(c, load_word(c, addr)) + " (then) (else (set " + ok + " (const bool 0))))");
      continue;
    }
    if (f != flags.end()) c.line("(if " + f->second + " (then) (else");
    const std::string x = c.fresh();
    c.line("(let " + x + " double (i2f double (const " + wty() + " 0)))");
    const std::string is = word_flt(c, addr, load_word(c, addr), x);
    c.line("(if " + is + " (then) (else (set " + ok + " (const bool 0))))");
    if (f != flags.end()) c.line("))");
  }
  c.line("(if " + ok + " (then (goto " + lbl(copy_pc) + ")))");
}

// The landing pcs of a function with versioned loops: the instructions of the slow copies the exits go to.
std::set<std::size_t> ver_landing(std::set<std::size_t> landing, const VerLoops &ver) {
  landing.insert(ver.exit_pcs.begin(), ver.exit_pcs.end());
  return landing;
}

// The code a + - * of a versioned loop's fast copy runs after its slow path, when its result is not a small integer
// (empty: none): the Floats that operators of the copy left unboxed for a later reader (unboxed, but the operands
// a .. last, which this operator reads) are boxed into their registers, since the slow copy reads the registers, and the
// code jumps to the slow copy's next instruction.
std::string ver_exit(Ctx &c, const VerLoops &ver, std::size_t idx, int ty_a, int ty_b,
                     const std::map<unsigned, Unboxed> &unboxed, unsigned a, unsigned last) {
  const auto it = ver.exit_to.find(idx);
  if (it == ver.exit_to.end() || ty_a != kTySmall || ty_b != kTySmall) return std::string();
  std::string code;
  for (const auto &u : unboxed) {
    if (u.first >= a && u.first <= last) continue;
    code += "(if " + u.second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(u.first) + " " + u.second.d + "))))\n  ";
  }
  return code + "(goto " + lbl(it->second) + ")";
}

// Floats kept in doubles across calls (docs/notes/mrbbc-pathb.md, "Floats across calls"): the instructions whose reads and
// writes of the frame are all in reg_use, with no block of the frame run in them and no jump. An unboxed temporary may sit
// across one that neither reads nor writes it (lower_irep's unboxed_reader), and one boxes only the unboxed locals it reads
// (flt_local): a callee never sees this frame's registers, a nested block reads none of these locals (unbox_local), and the
// slot of an unboxed value keeps a valid older value for the collector. A call with a block, ENTER, the rest (reg_use's all,
// APOST's writes) and the catch opcodes are not among them.
bool flt_window_op(const mrb::Insn &in) {
  switch (in.op) {
    case mrb::OP_GETIDX: case mrb::OP_GETIDX0: case mrb::OP_SETIDX: case mrb::OP_GETIV: case mrb::OP_SETIV:
    case mrb::OP_GETGV: case mrb::OP_SETGV: case mrb::OP_GETCONST: case mrb::OP_GETUPVAR: case mrb::OP_SETUPVAR:
    case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_ARRAY: case mrb::OP_ARRAY2:
    case mrb::OP_STRING: case mrb::OP_SYMBOL: case mrb::OP_STRCAT: case mrb::OP_HASH: case mrb::OP_RANGE_INC:
    case mrb::OP_RANGE_EXC: case mrb::OP_AREF: case mrb::OP_EQ:
      return !reg_use(in).all;
    default:
      return false;
  }
}

// reg_use for the Floats kept in doubles: a call without a block (SEND, SEND0, SSEND, SSEND0) passes nil as its block
// (emit_send's nil_block), so it does not read the register after its arguments, which reg_use counts to be safe
RegUse flt_reg_use(const mrb::Insn &in) {
  RegUse u = reg_use(in);
  if (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0) {
    const unsigned c = in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND ? in.args.at(2) : 0;
    const unsigned n = c & 0x0f, k = c >> 4;
    const unsigned blk = in.args.at(0) + (n == 15 ? 1 : n) + (k == 15 ? 1 : 2 * k) + 1;
    u.use.erase(std::remove(u.use.begin(), u.use.end(), blk), u.use.end());
    // (a self call's receiver is self: R[a] only takes it, as vm.c's OP_SSEND writes it, and the value; flt_ret_wide)
    if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0)
      u.use.erase(std::remove(u.use.begin(), u.use.end(), in.args.at(0)), u.use.end());
  }
  return u;
}

// whether r is among the registers of list
bool reg_in(const std::vector<unsigned> &list, unsigned r) { return std::find(list.begin(), list.end(), r) != list.end(); }

// Floats returned unboxed (docs/notes/mrbbc-pathb.md, "Floats across calls"): a method body that may return a Float an
// operator left in a double. Its RETURN of R[r] comes right after the + - * or / that writes R[r] (a temporary), or returns
// a local that such an operator's result is moved into, with no jump landing on the RETURN; the body has no catch table,
// gives no instance it owns (esc's producer) and no values (multi_ret). The function takes the caller's request on entry
// (mrbbc_fret_take, in root_frame). Asked, such a RETURN whose operand is unboxed gives the double to the runtime
// (mrbbc_fret_give) and not a box; else it boxes as before. A call whose value a Float operator reads (lower_irep's
// fret_site) asks in the branch that calls the body's function (emit_method_branches, mrbbc_fret_ask), and after the call
// takes the double when one was given (mrbbc_fret_got, mrbbc_fret_val), so its reader works on it. Any other path of the
// call (a method defined later, method_missing, send, a native method) asks nothing and gives a value as before.
bool flt_ret_wide(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing);
bool flt_ret_catches_ok(const mrb::Irep &body);
std::size_t flt_ret_region(const mrb::Irep &body, const std::vector<mrb::Insn> &insns);
bool flt_ret(Shared &sh, const mrb::Irep &body) {
  auto it = sh.flt_ret.find(&body);
  if (it != sh.flt_ret.end()) return it->second;
  sh.flt_ret[&body] = false;  // (while it is decided: a body that returns its own call's value, flt_ret_wide)
  bool ok = flt_inline() && flt_ret_catches_ok(body) && sh.pruned.count(&body) == 0 && multi_ret(sh, body) == 0;
  const auto e = sh.esc.find(&body);
  if (e != sh.esc.end() && e->second.producer) ok = false;
  bool any = false;
  if (ok) {
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
    const std::set<std::size_t> landing = landing_pcs(body, insns);
    auto arith = [](const mrb::Insn &m) {
      return m.op == mrb::OP_ADD || m.op == mrb::OP_SUB || m.op == mrb::OP_MUL || m.op == mrb::OP_DIV;
    };
    std::set<std::uint32_t> locals;  // the locals an operator's result is moved into right after it
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op == mrb::OP_MOVE && arith(insns[i - 1]) && insns[i - 1].args.at(0) == in.args.at(1) &&
          in.args.at(0) >= 1 && in.args.at(0) < body.nlocals)
        locals.insert(in.args.at(0));
    }
    for (std::size_t i = 1; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_RETURN || landing.count(in.pc) != 0) continue;
      const std::uint32_t r = in.args.at(0);
      if (locals.count(r) != 0) any = true;
      if (!arith(insns[i - 1]) || insns[i - 1].args.at(0) != r || r < body.nlocals) continue;
      // (not a sum of Strings or Arrays: the last write of its left operand before it makes no such value)
      bool other = false;
      for (std::size_t k = i - 1; k-- > 0;) {
        const mrb::Insn &w = insns[k];
        if (ext_prefix(w) || !reg_in(reg_use(w).def, r)) continue;
        other = w.op == mrb::OP_STRING || w.op == mrb::OP_STRCAT || w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2 ||
                w.op == mrb::OP_HASH || w.op == mrb::OP_LOADSYM;
        break;
      }
      if (!other) any = true;
    }
    if (!body.catches.empty()) any = false;  // (only flt_ret_wide's returns, outside the protected regions)
    if (!any) any = flt_ret_wide(sh, body, insns, landing);
    if (!any) any = flt_ret_region(body, insns) != SIZE_MAX;  // (a Float returned from a protected region)
  }
  sh.flt_ret[&body] = ok && any;
  return ok && any;
}

// Wider Float returns (docs/notes/mrbbc-pathb.md, "Wider Float returns"): a body with a catch table may give a Float from a
// RETURN outside every protected region (such a RETURN is in the method's own function, which took the request; a region's
// function has none), when every handler is a rescue (an ensure clause's returns are held through retpend).
bool flt_ret_catches_ok(const mrb::Irep &body) {
  for (const mrb::Catch &h : body.catches) {
    if (h.type != 0) return false;  // (MRB_CATCH_RESCUE)
  }
  return true;
}

// Float locals of a function with a rescue (docs/notes/mrbbc-pathb.md, "Unboxed Floats across rescues"): a function whose
// catch table is one rescue (no ensure), lowered as one protected region (shape: lower_irep's single rescue, whose handler
// is in the function's own code). The region is a function of its own, which mrbbc_protect runs and a raise leaves by a
// long jump, so each function keeps its own pair of each local (lower_irep's flt_ctx_pairs): the code around the protect
// call boxes its locals before it, the region boxes its own at each of its exits (finish_region), and a local is taken only
// when it is dead where the handler starts (unbox_local), so the double a raise loses is never read.
std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> flt_catch_pairs(Ctx &oc, const std::vector<Region *> &regions,
                                                                         const std::map<std::uint32_t, Unboxed> &own) {
  std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> out;
  out[&oc] = own;
  for (Region *r : regions) {
    Ctx &rc = *r->ctx;
    std::string pairs;
    for (const auto &e : own) {
      const Unboxed u{rc.fresh(), rc.fresh()};
      pairs += "  (let " + u.d + " double (i2f double (const " + wty() + " 0)))\n";
      pairs += "  (let " + u.flag + " bool (const bool 0))\n";
      out[&rc][e.first] = u;
    }
    const std::string prologue = rc.body.str();
    rc.body.str(std::string());
    rc.body << pairs << prologue;
  }
  return out;
}

// A Float returned from a protected region (`def f(a, b) = a / b rescue 0.0`): the body's one rescue covers code whose last
// instruction is a + - * / of a temporary R (or a MOVE of a local into it, which gives the local's double), and the code right after the region is RETURN R or a JMP to one. The index of
// that operator, or SIZE_MAX. lower_irep (in flt_catch_mode) has the region take the request again (the function took it
// on entry and posts it again right before the protect call), and the region's end gives the operator's unboxed result.
std::size_t flt_ret_region(const mrb::Irep &body, const std::vector<mrb::Insn> &insns) {
  if (body.catches.size() != 1 || body.catches[0].type != 0) return SIZE_MAX;
  const mrb::Catch &h = body.catches[0];
  for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.pc + in.len != h.end || in.pc < h.begin) continue;
    const bool local = in.op == mrb::OP_MOVE && in.args.at(1) >= 1 && in.args.at(1) < body.nlocals;  // (an unboxed local's)
    if (in.op != mrb::OP_ADD && in.op != mrb::OP_SUB && in.op != mrb::OP_MUL && in.op != mrb::OP_DIV && !local) return SIZE_MAX;
    const std::uint32_t r = in.args.at(0);
    if (r < body.nlocals) return SIZE_MAX;
    const mrb::Insn *nx = &insns[i + 1];
    if (nx->op == mrb::OP_JMP) {
      const std::size_t t = jump_target(*nx, s16(nx->args.at(0)));
      nx = nullptr;
      for (const mrb::Insn &m : insns) {
        if (m.pc == t) nx = &m;
      }
    }
    return nx != nullptr && nx->op == mrb::OP_RETURN && nx->args.at(0) == r ? i : SIZE_MAX;
  }
  return SIZE_MAX;
}

// The region's own request (flt_ret_region): taken first thing in the region's function
std::string flt_region_take(Ctx &rc) {
  const std::string f = rc.fresh();
  const std::string prologue = rc.body.str();
  rc.body.str(std::string());
  rc.body << "  (let " << f << " long (call long &\"mrbbc_fret_take\"))\n" << prologue;
  return f;
}

// and posted again right before the protect call when the function was asked
void flt_region_ask(Ctx &c, const std::string &fret) {
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + fret + " (const long 0)))");
  c.line("(if " + asked + " (then (eval (call void &\"mrbbc_fret_ask\"))))");
}

bool flt_catch_mode(const mrb::Irep &irep, Kind kind, bool shape) {
  return flt_inline() && !irep.catches.empty() && kind != Kind::Class && shape && flt_ret_catches_ok(irep);
}

// The reads and writes of the rescue opcodes, for the liveness of flt_catch_mode: EXCEPT writes R[a], RESCUE reads R[a] and
// R[b] and writes R[b], RAISEIF reads R[a] (a raise leaves the function's code).
template <class D, class U>
bool flt_catch_use(const mrb::Insn &in, D def, U use) {
  if (in.op == mrb::OP_EXCEPT) {
    def(in.args.at(0));
  } else if (in.op == mrb::OP_RESCUE) {
    def(in.args.at(1));
    use(in.args.at(0));
    use(in.args.at(1));
  } else if (in.op == mrb::OP_RAISEIF) {
    use(in.args.at(0));
  } else {
    return false;
  }
  return true;
}

// The returns flt_ret's first pass does not take: a RETURN of R (a temporary) that a jump lands on, whose fallthrough or a
// JMP to it comes right after a + - * / of R (lower_irep folds such a jump into the return, fret_jump); a RETURN right
// after a blockless call of R to a name some body of which may give its Float (a body that returns another's value: the
// call asks, and the return gives what it got); a RETURN of a local that such a call's value is moved into; and, in a body
// with a catch table (flt_ret_catches_ok), those and flt_ret's own outside every protected region.
bool flt_ret_wide(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, const std::set<std::size_t> &landing) {
  auto arith = [](const mrb::Insn &m) {
    return m.op == mrb::OP_ADD || m.op == mrb::OP_SUB || m.op == mrb::OP_MUL || m.op == mrb::OP_DIV;
  };
  auto fcall = [&](const mrb::Insn &m) {
    if (m.op != mrb::OP_SEND && m.op != mrb::OP_SSEND && m.op != mrb::OP_SEND0 && m.op != mrb::OP_SSEND0) return false;
    if (m.args.at(1) >= body.syms.size()) return false;
    const auto named = sh.methods_named.find(sym_at(body, m.args.at(1), m.pc));
    if (named == sh.methods_named.end() || named->first == "initialize") return false;
    for (int k : named->second) {
      if (fret_target(sh, k)) return true;
    }
    return false;
  };
  auto protected_pc = [&](std::size_t pc) {
    for (const mrb::Catch &h : body.catches) {
      if (pc >= h.begin && pc < h.end) return true;
    }
    return false;
  };
  // R's value at insns[q] is an operator's or such a call's (q is the instruction before the return or the jump)
  auto gives = [&](std::size_t q, std::uint32_t R) {
    const mrb::Insn &m = insns[q];
    if (ext_prefix(m) || m.args.empty() || m.args.at(0) != R || protected_pc(m.pc)) return false;
    if (fcall(m)) return true;
    if (!arith(m)) return false;
    // (not a sum of Strings or Arrays, as flt_ret's: the last write of its left operand before it makes no such value)
    for (std::size_t k = q; k-- > 0;) {
      const mrb::Insn &w = insns[k];
      if (ext_prefix(w) || !reg_in(reg_use(w).def, R)) continue;
      return !(w.op == mrb::OP_STRING || w.op == mrb::OP_STRCAT || w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2 ||
               w.op == mrb::OP_HASH || w.op == mrb::OP_LOADSYM);
    }
    return true;
  };
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
  std::set<std::uint32_t> locals;  // the locals an operator's result or such a call's is moved into right after it
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_MOVE && in.args.at(0) >= 1 && in.args.at(0) < body.nlocals && landing.count(in.pc) == 0 &&
        gives(i - 1, in.args.at(1)))
      locals.insert(in.args.at(0));
  }
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op != mrb::OP_RETURN || protected_pc(in.pc)) continue;
    const std::uint32_t r = in.args.at(0);
    if (r < body.nlocals) {
      if (body.catches.empty() && locals.count(r) != 0) return true;
      continue;
    }
    if (gives(i - 1, r) && (landing.count(in.pc) == 0 || body.catches.empty())) return true;
    if (!body.catches.empty() || landing.count(in.pc) == 0) continue;
    for (std::size_t j = 1; j < insns.size(); ++j) {
      const mrb::Insn &m = insns[j];
      if (m.op == mrb::OP_JMP && jump_target(m, s16(m.args.at(0))) == in.pc && gives(j - 1, r)) return true;
    }
  }
  return false;
}

// Rest parameters that do not escape (docs/notes/mrbbc-pathb.md, "Rest parameters that do not escape"; the JIT's varargs
// in miura1729's survey). A method's `*a` is an Array made at every call (mrbbc_bind). When the body only indexes it, asks
// its size, or passes it on in a splat call, the Array is not needed: the bind leaves R(rest) as the Integer count, and the
// elements (up to kVrestMax) are copied into extra registers of the frame (ext + 1 ..; ext and the register after the
// elements are the scratch of a forwarding call's vector). Any other read of R(rest) makes the Array first
// (mrbbc_vrest_force), which then stays in R(rest): from the bind on, R(rest) holds the count or the Array, and the uses
// below read either. The plan is all or nothing per method; nothing about the callers changes, so a redefined method, send,
// method_missing and define_method see the same calls as before.
constexpr unsigned kVrestMax = 8;  // the runtime's MRBBC_VREST_MAX

struct VrestPlan {
  bool on = false;
  unsigned reg = 0;    // R(rest)
  unsigned ext = 0;    // the first extra register (set by lower_irep)
  std::set<std::size_t> force;                   // pcs whose instruction reads R(rest) as an Array: made before it
  std::set<std::size_t> getidx;                  // GETIDX of a copy of R(rest), or GETIDX0 of R(rest)
  std::map<std::size_t, long> send0;             // SEND0 of a copy of R(rest): size/length 0, empty? 1, first 2, last 3
  std::set<std::size_t> arycat;                  // `LOADNIL x; MOVE x+1 R(rest); ARYCAT x` of a forwarding splat
  std::map<std::size_t, unsigned> splat_send;    // the call of that splat (pc -> x)
  std::map<std::size_t, bool> iter;              // the SENDB of an iter_inline loop over a copy (vrest_iter_site) -> value read
  std::map<std::size_t, std::map<unsigned, unsigned>> pass;  // a call passing a copy whole (vrest_pass_site): pc -> pos -> reg
};

// The calls that may see a method's locals by name: such a method keeps its Array.
bool vrest_reflective(const std::string &name) {
  static const std::set<std::string> names = {"binding", "eval", "local_variables", "local_variable_get",
                                              "local_variable_set", "local_variable_defined?", "instance_eval",
                                              "instance_exec", "class_eval", "module_eval"};
  return names.count(name) != 0;
}

bool vrest_send_op(int op) {
  return op == mrb::OP_SEND || op == mrb::OP_SEND0 || op == mrb::OP_SENDB || op == mrb::OP_SSEND || op == mrb::OP_SSEND0 ||
         op == mrb::OP_SSENDB;
}

// Whether irep, or a block below it (nested), may read or write register r of the method, or names a reflective call.
bool vrest_tree_clean(const mrb::Irep &irep, unsigned r, bool nested) {
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    // a block's upvar of the register (at any level, to be safe), or a zsuper in a block (ARGARY reads the parameters)
    if (nested && (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) == r) return false;
    if (nested && in.op == mrb::OP_ARGARY) return false;
    if (vrest_send_op(in.op) && vrest_reflective(sym_at(irep, in.args.at(1), in.pc))) return false;
  }
  for (const mrb::Irep &child : irep.reps) {
    if (!vrest_tree_clean(child, r, true)) return false;
  }
  return true;
}

// Whether the instruction may write register r (more than reg_use's subset: every opcode with a destination writes its first
// operand).
bool vrest_writes(const mrb::Insn &in, unsigned r) {
  if (in.args.empty() || ext_prefix(in)) return false;
  const std::vector<std::uint32_t> &x = in.args;
  switch (in.op) {
    case mrb::OP_ENTER: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
    case mrb::OP_SETMCNST: case mrb::OP_SETUPVAR: case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_BREAK:
    case mrb::OP_ARYPUSH: case mrb::OP_SETIDX: case mrb::OP_ASET:
      return false;
    case mrb::OP_APOST: return r >= x[0] && r <= x[0] + x[2];
    case mrb::OP_ARGARY: return r == x[0] || r == x[0] + 1;
    default: return x[0] == r;
  }
}

// Whether the instruction reads register r (reg_use, with the keyword and block opcodes of a method, which read only the
// keyword hash and the block).
bool vrest_reads(const mrb::Insn &in, unsigned r) {
  if (ext_prefix(in)) return false;
  switch (in.op) {
    case mrb::OP_ENTER: case mrb::OP_KEY_P: case mrb::OP_KARG: case mrb::OP_KEYEND: case mrb::OP_BLKPUSH: case mrb::OP_NOP:
      return false;
    default: break;
  }
  const RegUse u = reg_use(in);
  return u.all || std::find(u.use.begin(), u.use.end(), r) != u.use.end();
}

// Rest parameters walked by a block builtin (docs/notes/mrbbc-pathb.md, "Rest parameters walked by a block builtin"):
// insns[idx] is a MOVE d R(rest) of a temporary d, and d is the receiver of an iter_inline site of an Array's builtin (each,
// map, select, reject, inject, sum, count, any?, all?, each_with_index, each_with_object) a few quiet instructions later (its
// arguments and its BLOCK). The loop walks the extra registers (mrbbc_it_vbegin, mrbbc_it_vstep): the block cannot reach
// R(rest) (vrest_tree_clean), so nothing changes them under it. The value of each and each_with_index is the receiver: when
// a later instruction may read it, the Array is made there (mrbbc_vrest_make, which R(rest) keeps from then on).
bool vrest_iter_site(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, Kind kind,
                     const std::set<std::size_t> &targets, const std::function<bool(const mrb::Insn &, unsigned)> &quiet,
                     VrestPlan &v, std::set<std::size_t> &claimed) {
  const unsigned d = insns[idx].args.at(0);
  const std::map<std::size_t, IterSite> sites = iter_inline_sites(sh, irep, insns, kind);
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 6; ++j) {
    const mrb::Insn &m = insns[j];
    if (m.op == mrb::OP_SENDB && m.args.at(0) == d && targets.count(m.pc) == 0) {
      const auto s = sites.find(m.pc);
      if (s == sites.end()) return false;
      const int k = s->second.kind;
      if (k != kItEach && k != kItMap && k != kItSelect && k != kItReject && k != kItInject && k != kItInjectInit &&
          k != kItSum && k != kItCount && k != kItAny && k != kItAll && k != kItEachWithIndex && k != kItEachWithObject)
        return false;
      // whether the call's value may be read: a straight path from it reads d before it writes it, or leaves through a jump
      bool read = false;
      if (k == kItEach || k == kItEachWithIndex) {
        read = true;
        for (std::size_t q = j + 1; q < insns.size(); ++q) {
          const mrb::Insn &w = insns[q];
          if (ext_prefix(w)) continue;
          const RegUse u = reg_use(w);
          if (u.all || std::find(u.use.begin(), u.use.end(), d) != u.use.end() || is_jump_op(w.op)) break;
          if (w.op == mrb::OP_RETNIL || w.op == mrb::OP_RETSELF || w.op == mrb::OP_RETTRUE || w.op == mrb::OP_RETFALSE ||
              w.op == mrb::OP_RETURN || vrest_writes(w, d) || std::find(u.def.begin(), u.def.end(), d) != u.def.end()) {
            read = false;
            break;
          }
        }
      }
      v.iter[m.pc] = read;
      claimed.insert(j);
      return true;
    }
    if (m.op != mrb::OP_BLOCK && !quiet(m, d)) return false;
    if (m.op == mrb::OP_BLOCK && (targets.count(m.pc) != 0 || m.args.at(0) == d)) return false;
  }
  return false;
}

// the site s at pc, with the extra registers of the rest parameter it walks (vrest_iter_site)
IterSite vrest_iter(const Ctx &c, const VrestPlan &v, const IterSite &s, std::size_t pc) {
  IterSite out = s;
  const auto it = v.iter.find(pc);
  if (!v.on || it == v.iter.end()) return out;
  out.vext = c.reg(v.ext);
  out.vrest = c.reg(v.reg);
  out.vval = it->second;
  return out;
}

// The sites as iter_stack_frame sees them: a map, select or reject of a rest parameter's copy (vrest_iter_site) keeps its block
// no longer than the call, as each does. Its receiver is the count or the rest's Array, never a Lazy, so the other path is
// Array#map, which yields during the call.
std::map<std::size_t, IterSite> vrest_stack_sites(const std::map<std::size_t, IterSite> &sites, const VrestPlan &v) {
  std::map<std::size_t, IterSite> out = sites;
  for (auto &e : out) {
    if (v.on && v.iter.count(e.first) != 0) e.second.kind = kItEach;
  }
  return out;
}

const VargsBody *vargs_method(Shared &sh, int m);

// Rest parameters passed whole to a method that only indexes them (docs/notes/mrbbc-pathb.md, "Rest parameters passed to
// a method that indexes them"): insns[idx] is a MOVE d R(rest) of a temporary d, and d is argument pos of a blockless
// SEND or SSEND of 1 to 14 positional arguments and no keywords, a few quiet instructions later (no jump lands on them,
// they leave d alone and do not read R(rest)), where some method of the call's name takes pos as values (vargs_method).
// The call is then a site of vargs_sites's kind (vrest_pass_sites): its asked branches hand the callee the extra
// registers (mrbbc_vrest_ask), and every other path makes the Array (mrbbc_vrest_make).
bool vrest_pass_site(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                     const std::set<std::size_t> &targets, const std::function<bool(const mrb::Insn &, unsigned)> &quiet,
                     VrestPlan &v) {
  const unsigned d = insns[idx].args.at(0);
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 17; ++j) {
    const mrb::Insn &m = insns[j];
    if (targets.count(m.pc) != 0) return false;
    if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND) && m.args.size() >= 3 && !ext_prefix(m)) {
      const unsigned a = m.args[0], n = m.args[2] & 0x0f, k = m.args[2] >> 4;
      if (k != 0 || n == 0 || n > 14 || d <= a || d > a + n) return false;
      const auto named = sh.methods_named.find(sym_at(irep, m.args[1], m.pc));
      if (named == sh.methods_named.end()) return false;
      bool takes = false;
      for (int id : named->second) {
        const VargsBody *vb = vargs_method(sh, id);
        takes = takes || (vb != nullptr && vb->caps.count(d - a) != 0);
      }
      if (!takes) return false;
      v.pass[m.pc][d - a] = d;
      return true;
    }
    if (!quiet(m, d)) return false;
  }
  return false;
}

// The calls of a method whose rest parameter is passed on whole (vrest_pass_site), added to vsites: each passed copy is an
// argument the call's asked branches take as values; the methods asked are those that take every argument of the site.
void vrest_pass_sites(Shared &sh, const VrestPlan &v, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                      VargsSites &vs) {
  if (!v.on || v.pass.empty()) return;
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const auto it = v.pass.find(insns[idx].pc);
    if (it == v.pass.end()) continue;
    const mrb::Insn &in = insns[idx];
    auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end()) continue;
    auto at = vs.calls.find(idx);
    if (at == vs.calls.end()) {
      VargsCall call;
      call.recv = in.op == mrb::OP_SEND;
      for (int m : named->second) {
        if (vargs_method(sh, m) != nullptr) call.ids.insert(m);
      }
      at = vs.calls.emplace(idx, call).first;
    }
    for (const auto &pp : it->second) {
      VargsArg arg;
      arg.pos = pp.first;
      arg.reg = pp.second;
      arg.array_idx = SIZE_MAX;
      arg.vrest = static_cast<int>(v.reg);
      arg.vext = v.ext;
      at->second.args.push_back(arg);
      for (auto id = at->second.ids.begin(); id != at->second.ids.end();) {
        const VargsBody *vb = vargs_method(sh, *id);
        if (vb == nullptr || vb->caps.count(pp.first) == 0) id = at->second.ids.erase(id); else ++id;
      }
    }
  }
}

VrestPlan vrest_plan(Shared &sh, const mrb::Irep &irep, Kind kind, const Params &p) {
  VrestPlan v;
  if (kind != Kind::Method || p.rest == 0 || p.noblock || !irep.catches.empty()) return v;
  const unsigned R = static_cast<unsigned>(1 + p.req + p.opt);
  if (!vrest_tree_clean(irep, R, false)) return v;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  // the pcs a jump lands on (and the entries ENTER picks for the optional parameters): a pattern does not span one
  std::set<std::size_t> targets;
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) targets.insert(jump_target(in, s16(in.args.at(0))));
    if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL)
      targets.insert(jump_target(in, s16(in.args.at(1))));
    if (i >= 1 && static_cast<long>(i) <= p.opt + 1) targets.insert(in.pc);
  }
  auto builtin = [&](const std::string &name) {
    return sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && (!sh.gems || sh.gems->tokens(name).empty());
  };
  auto has = [](const std::vector<unsigned> &regs, unsigned r) { return std::find(regs.begin(), regs.end(), r) != regs.end(); };
  // the instructions between a copy of R(rest) into d and its use: no jump lands on them, and they neither touch d nor read
  // R(rest)
  auto quiet = [&](const mrb::Insn &m, unsigned d) {
    if (targets.count(m.pc) != 0 || ext_prefix(m)) return false;
    const RegUse u = reg_use(m);
    return !u.all && !has(u.use, d) && !has(u.def, d) && !has(u.use, R) && !vrest_writes(m, d);
  };
  std::set<std::size_t> claimed;  // instruction indices a pattern lowers
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const mrb::Insn &in = insns[idx];
    if (in.op == mrb::OP_ENTER && in.pc == 0) continue;
    if (vrest_writes(in, R)) return VrestPlan();
    if (claimed.count(idx) != 0 || !vrest_reads(in, R)) continue;
    // `a[0]`: GETIDX0 of R(rest) into a temporary
    if (in.op == mrb::OP_GETIDX0 && in.args.at(1) == R && in.args.at(0) >= irep.nlocals) {
      v.getidx.insert(in.pc);
      continue;
    }
    if (in.op == mrb::OP_MOVE && in.args.at(1) == R && in.args.at(0) >= irep.nlocals) {
      const unsigned d = in.args.at(0);
      bool done = false;
      // `a.size`, `a.length`, `a.empty?`, `a.first`, `a.last` of the builtin
      if (idx + 1 < insns.size() && insns[idx + 1].op == mrb::OP_SEND0 && insns[idx + 1].args.at(0) == d &&
          targets.count(insns[idx + 1].pc) == 0) {
        static const std::map<std::string, long> codes = {{"size", 0}, {"length", 0}, {"empty?", 1}, {"first", 2}, {"last", 3},
                                                          {"sum", 4}};
        const std::string name = sym_at(irep, insns[idx + 1].args.at(1), insns[idx + 1].pc);
        const auto it = codes.find(name);
        if (it != codes.end() && builtin(name)) {
          v.send0[insns[idx + 1].pc] = it->second;
          claimed.insert(idx + 1);
          done = true;
        }
      }
      // `a[i]`: the index is set after the copy, then GETIDX of the copy
      for (std::size_t j = idx + 1; !done && j < insns.size() && j <= idx + 9; ++j) {
        const mrb::Insn &m = insns[j];
        if (m.op == mrb::OP_GETIDX && m.args.at(0) == d && j > idx + 1 && targets.count(m.pc) == 0) {
          v.getidx.insert(m.pc);
          claimed.insert(j);
          done = true;
        }
        if (done || !quiet(m, d)) break;
      }
      // `f(*a)`: LOADNIL x; MOVE x+1 R(rest); ARYCAT x; ...; a call of R[x-1] with the splat R[x]
      if (!done && d >= 2 && idx >= 1 && idx + 1 < insns.size() && insns[idx - 1].op == mrb::OP_LOADNIL &&
          insns[idx - 1].args.at(0) == d - 1 && insns[idx + 1].op == mrb::OP_ARYCAT && insns[idx + 1].args.at(0) == d - 1 &&
          targets.count(in.pc) == 0 && targets.count(insns[idx + 1].pc) == 0) {
        const unsigned x = d - 1;
        for (std::size_t j = idx + 2; j < insns.size() && j <= idx + 18; ++j) {
          const mrb::Insn &m = insns[j];
          if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SENDB || m.op == mrb::OP_SSEND || m.op == mrb::OP_SSENDB) &&
              m.args.at(0) + 1 == x && (m.args.at(2) & 0x0fu) == 15 && targets.count(m.pc) == 0) {
            v.arycat.insert(insns[idx + 1].pc);
            v.splat_send[m.pc] = x;
            claimed.insert(idx + 1);
            claimed.insert(j);
            done = true;
            break;
          }
          if (!quiet(m, x)) break;
        }
      }
      if (!done) done = vrest_iter_site(sh, irep, insns, idx, kind, targets, quiet, v, claimed);
      if (!done) done = vrest_pass_site(sh, irep, insns, idx, targets, quiet, v);
      if (done) continue;
    }
    v.force.insert(in.pc);
  }
  // worth it only when some use keeps the count
  v.on = !v.getidx.empty() || !v.send0.empty() || !v.splat_send.empty() || !v.iter.empty() || !v.pass.empty();
  v.reg = R;
  return v;
}

// The lowering of a planned instruction (vrest_plan), before its own: true when this is all of it. A use that reads R(rest)
// as an Array makes it first; a forwarding call whose lowering read the splat register another way (failed) makes the
// splat's Array instead.
bool emit_vrest(Ctx &c, const VrestPlan &v, const mrb::Insn &in, bool failed) {
  const std::vector<std::uint32_t> &x = in.args;
  const std::string ext = c.reg(v.ext);
  if (v.force.count(in.pc) != 0) {
    c.line("(eval (call void &\"mrbbc_vrest_force\" " + c.reg(v.reg) + " " + ext + "))");
    return false;
  }
  if (v.getidx.count(in.pc) != 0) {
    if (in.op == mrb::OP_GETIDX0) {
      c.line("(eval (call void &\"mrbbc_vrest_getidx0\" " + c.reg(x[0]) + " " + c.reg(v.reg) + " " + ext + "))");
    } else {
      c.line("(eval (call void &\"mrbbc_vrest_getidx\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " +
             c.reg(v.reg) + " " + ext + "))");
    }
    return true;
  }
  if (const auto it = v.send0.find(in.pc); it != v.send0.end()) {
    c.line("(eval (call void &\"mrbbc_vrest_send0\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + ext + " (const long " +
           num(it->second) + ")))");
    return true;
  }
  if (v.arycat.count(in.pc) != 0) {
    c.line("(eval (call void &\"mrbbc_vrest_arycat\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
    return true;
  }
  if (const auto it = v.splat_send.find(in.pc); it != v.splat_send.end() && failed) {
    c.line("(eval (call void &\"mrbbc_vrest_force\" " + c.reg(it->second) + " " + ext + "))");
  }
  return false;
}

// Whether the lowering of a forwarding call (body text from its start) took the splat only through vrest_call_args: no other
// mention of R[x]'s IR name.
bool vrest_send_ok(const Ctx &c, const std::string &text, unsigned x) {
  if (!c.vrest_used) return false;
  const std::string name = c.reg(x);
  for (std::size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
    const std::size_t end = at + name.size();
    if (end >= text.size() || text[end] < '0' || text[end] > '9') return false;
  }
  return true;
}

const VargsBody *vargs_method(Shared &sh, int m);

// Array arguments that do not escape, passed on (docs/notes/mrbbc-pathb.md, "Array arguments passed on and calls with a
// receiver"). insns[i] is a MOVE t j of a parameter j to a temporary t. It is a pass when, in straight-line code that no
// jump lands in, a SEND or SSEND of 1 to 14 positional arguments (no keywords) takes t as its argument at position pos,
// the instructions in between leave t alone (keep), and some method of the name takes pos as values (vargs_method).
// The pass is recorded in passes (the call's pc, pos -> j).
bool vargs_pass(Shared &sh, const mrb::Irep &body, const std::vector<mrb::Insn> &insns, std::size_t i, unsigned j,
                const std::set<std::size_t> &landing, const std::function<bool(const mrb::Insn &, unsigned)> &keep,
                std::map<std::size_t, std::map<unsigned, unsigned>> &passes) {
  const unsigned t = insns[i].args.at(0);
  for (std::size_t q = i + 1; q < insns.size() && q <= i + 17; ++q) {
    const mrb::Insn &m = insns[q];
    if (landing.count(m.pc) != 0) return false;
    if (ext_prefix(m)) continue;
    if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND) && m.args.size() >= 3) {
      const unsigned a = m.args[0], n = m.args[2] & 0x0f, k = m.args[2] >> 4;
      if (k == 0 && n >= 1 && n <= 14 && t > a && t <= a + n) {
        auto named = sh.methods_named.find(sym_at(body, m.args[1], m.pc));
        if (named == sh.methods_named.end()) return false;
        bool takes = false;
        for (int id : named->second) {
          const VargsBody *vb = vargs_method(sh, id);
          takes = takes || (vb != nullptr && vb->caps.count(t - a) != 0);
        }
        if (!takes) return false;
        passes[m.pc][t - a] = j;
        return true;
      }
    }
    if (!keep(m, t)) return false;
  }
  return false;
}

// The passes of vargs_body kept: a parameter passed on once, by a body that jumps only forward (the pass runs at most
// once, so the array a method that keeps it gets is made once), with no index of it after the pass (a method that is
// passed the array may change it). A parameter that fails is not fused at all.
void vargs_pass_check(const std::vector<mrb::Insn> &insns,
                      const std::map<std::size_t, VargsBody::Use> &uses, std::set<unsigned> &ok,
                      std::map<std::size_t, std::map<unsigned, unsigned>> &passes) {
  if (passes.empty()) return;
  bool back = false;
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) back = back || jump_target(in, s16(in.args.at(0))) <= in.pc;
    if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL)
      back = back || jump_target(in, s16(in.args.at(1))) <= in.pc;
  }
  std::map<unsigned, std::size_t> site, count;
  for (const auto &e : passes) {
    for (const auto &pp : e.second) {
      site[pp.second] = e.first;
      ++count[pp.second];
    }
  }
  std::set<unsigned> bad;
  for (const auto &e : count) {
    if (back || e.second != 1 || ok.count(e.first) == 0) bad.insert(e.first);
  }
  for (const auto &u : uses) {
    auto at = site.find(u.second.param);
    if (at != site.end() && u.first > at->second) bad.insert(u.second.param);
  }
  for (unsigned j : bad) ok.erase(j);
  for (auto it = passes.begin(); it != passes.end();) {
    for (auto pp = it->second.begin(); pp != it->second.end();) {
      if (ok.count(pp->second) == 0) pp = it->second.erase(pp); else ++pp;
    }
    if (it->second.empty()) it = passes.erase(it); else ++it;
  }
}

// Array arguments that do not escape (docs/notes/mrbbc-pathb.md, "Array arguments read by index"). A required parameter
// j (at most the 14th) of a method body qualifies when the body reads it only as the receiver of an index:
//   - GETIDX0 d j, with d and d+1 not j;
//   - MOVE t j for a temporary t, then, in straight-line code that no jump lands in, GETIDX t (or GETIDX0 t t). The
//     instructions in between are loads, moves, operators and sends that neither read nor write t;
// and no instruction writes j (a reassignment), reads it otherwise (a store, a send, a return, zsuper's ARGARY, an opcode
// reg_use does not model) or a block sees it. The body has no catch table, no block, no keyword or post parameters, and
// no call of a name that reads locals (binding, eval, ...). A GETIDX's index is a constant when the instruction before it
// is a LOADI of t+1. The caps: a parameter's slot keeps max(k) + 1 items when every index is a constant k >= 0, else
// kVargsCap (mrbbc_vargs_aref reads them with the length).
const VargsBody &vargs_body(Shared &sh, const mrb::Irep &body) {
  VargsBody &vb = sh.vargs[&body];
  if (vb.done) return vb;
  vb.done = true;
  if (!body.catches.empty() || !body.reps.empty() || sh.pruned.count(&body) != 0) return vb;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  if (insns.empty() || insns[0].op != mrb::OP_ENTER) return vb;
  const std::uint32_t aspec = insns[0].args.at(0);
  const unsigned req = (aspec >> 18) & 0x1f, post = (aspec >> 7) & 0x1f, key = (aspec >> 2) & 0x1f, kd = (aspec >> 1) & 1;
  if (post != 0 || key != 0 || kd != 0) return vb;
  static const std::set<std::string> reads_locals = {"binding", "local_variables", "eval", "instance_eval", "instance_exec",
                                                     "class_eval", "class_exec", "module_eval", "module_exec"};
  const std::set<std::size_t> landing = landing_pcs(body, insns);
  std::set<unsigned> ok;
  for (unsigned j = 1; j <= req && j <= 14 && j < body.nlocals; ++j) ok.insert(j);
  std::map<std::size_t, VargsBody::Use> uses;
  // between a MOVE t j and its GETIDX: an instruction that leaves t alone and does not jump
  auto passes = [&](const mrb::Insn &m, unsigned t) {
    switch (m.op) {
      case mrb::OP_MOVE: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2:
      case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
      case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
      case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_LOADSELF: case mrb::OP_LOADL:
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
      case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SSEND: case mrb::OP_SSEND0:
      case mrb::OP_ARRAY: case mrb::OP_ARRAY2:
        break;
      default:
        return false;
    }
    const RegUse u = reg_use(m);
    if (u.all || m.args.empty() || m.args[0] == t) return false;
    return std::find(u.use.begin(), u.use.end(), t) == u.use.end() && std::find(u.def.begin(), u.def.end(), t) == u.def.end();
  };
  for (std::size_t i = 1; i < insns.size() && !ok.empty(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in)) continue;
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB || in.op == mrb::OP_SSEND ||
         in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) &&
        reads_locals.count(sym_at(body, in.args.at(1), in.pc)) != 0)
      return vb;
    const RegUse u = reg_use(in);
    if (u.all) return vb;
    // a write of j (the operand A of any instruction but a jump's offset)
    if (!in.args.empty() && in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW) ok.erase(in.args[0]);
    for (unsigned r : u.def) ok.erase(r);
    for (unsigned r : u.use) {
      if (ok.count(r) == 0) continue;
      if (in.op == mrb::OP_GETIDX0 && in.args.at(1) == r && in.args[0] != r && in.args[0] + 1 != r) {
        uses[in.pc] = {r, true, 0};
        continue;
      }
      bool found = false;
      const unsigned t = in.args[0];
      if (in.op == mrb::OP_MOVE && in.args.at(1) == r && t >= body.nlocals) {
        for (std::size_t k = i + 1; k < insns.size() && k <= i + 17; ++k) {
          const mrb::Insn &m = insns[k];
          if (landing.count(m.pc) != 0) break;
          if (ext_prefix(m)) continue;
          if ((m.op == mrb::OP_GETIDX && m.args[0] == t) ||
              (m.op == mrb::OP_GETIDX0 && m.args[0] == t && m.args.at(1) == t)) {
            VargsBody::Use use{r, m.op == mrb::OP_GETIDX0, 0};
            const mrb::Insn *ld = k > i + 1 ? &insns[k - 1] : nullptr;
            long long kv = 0;
            if (!use.konst && ld != nullptr && ld->args.size() >= 1 && ld->args[0] == t + 1 && loadi_value(*ld, kv)) {
              use.konst = true;
              use.k = kv;
            }
            uses[m.pc] = use;
            found = true;
            break;
          }
          if (!passes(m, t)) break;
        }
        // or passed on whole to a call whose methods take it as values (vargs_pass)
        if (!found) found = vargs_pass(sh, body, insns, i, r, landing, passes, vb.passes);
      }
      if (!found) ok.erase(r);
    }
  }
  vargs_pass_check(insns, uses, ok, vb.passes);
  for (unsigned j : ok) vb.caps[j] = 0;
  for (const auto &e : vb.passes) {
    for (const auto &pp : e.second) vb.caps[pp.second] = kVargsCap;
  }
  for (const auto &e : uses) {
    auto cap = vb.caps.find(e.second.param);
    if (cap == vb.caps.end()) continue;
    vb.uses[e.first] = e.second;
    const long long want = e.second.konst && e.second.k >= 0 ? e.second.k + 1 : static_cast<long long>(kVargsCap);
    cap->second = static_cast<unsigned>(std::min<long long>(std::max<long long>(cap->second, want), kVargsCap));
  }
  return vb;
}

// Lambdas reused in a loop (docs/notes/mrbbc-pathb.md, "Lambdas reused in a loop"). The LAMBDA sites of irep whose Proc
// a later run of the same site may take over: the site writes a local L, and every read of L is a MOVE t L to a temporary
// t that, in straight-line code no jump lands in, is the receiver of a blockless SEND of call, lambda?, arity or
// parameters (names the program does not define) with no keywords; the instructions in between leave t alone. The call
// writes t, so after it only L holds the Proc. No nested irep reads or sets L (an upvar), and irep calls no method that
// reads locals (binding, eval, ...). So when the site runs again, the Proc that its last run made is unreachable unless
// L still holds it, and L is the register the site overwrites: the site remakes that Proc in place (mrbbc_clo_recycle)
// instead of allocating one. A Proc stored, passed, compared, returned or asked for its object_id is read some other
// way, and its site allocates as before.
std::set<std::size_t> clo_reuse_sites(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns) {
  std::set<std::size_t> out;
  std::map<unsigned, std::vector<std::size_t>> sites;  // a local -> the LAMBDA sites that write it
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_LAMBDA && in.args.at(0) >= 1 && in.args[0] < irep.nlocals) sites[in.args[0]].push_back(in.pc);
  }
  if (sites.empty()) return out;
  static const std::set<std::string> reads_locals = {"binding", "local_variables", "eval", "instance_eval", "instance_exec",
                                                     "class_eval", "class_exec", "module_eval", "module_exec"};
  static const std::set<std::string> queries = {"call", "lambda?", "arity", "parameters"};
  std::set<unsigned> bad;
  std::function<void(const mrb::Irep &)> upvars = [&](const mrb::Irep &ir) {
    for (const mrb::Irep &child : ir.reps) {
      for (const mrb::Insn &in : mrb::decode_iseq(child)) {
        if (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) bad.insert(in.args.at(1));
      }
      upvars(child);
    }
  };
  upvars(irep);
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  auto is_send = [](const mrb::Insn &m) {
    return m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 || m.op == mrb::OP_SENDB || m.op == mrb::OP_SSEND ||
           m.op == mrb::OP_SSEND0 || m.op == mrb::OP_SSENDB;
  };
  // the receiver use of a MOVE t L at insns[i]
  auto query_at = [&](std::size_t i, unsigned t) {
    for (std::size_t k = i + 1; k < insns.size() && k <= i + 17; ++k) {
      const mrb::Insn &m = insns[k];
      if (landing.count(m.pc) != 0) return false;
      if (ext_prefix(m)) continue;
      if ((m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0) && m.args.at(0) == t) {
        const std::string name = sym_at(irep, m.args.at(1), m.pc);
        const unsigned n = m.op == mrb::OP_SEND ? (m.args.at(2) & 0x0f) : 0, kw = m.op == mrb::OP_SEND ? (m.args.at(2) >> 4) : 0;
        return kw == 0 && n != 15 && queries.count(name) != 0 && sh.defined.count(name) == 0;
      }
      if (is_jump_op(m.op) || m.args.empty() || m.args[0] == t) return false;
      const RegUse u = reg_use(m);
      if (u.all || std::find(u.use.begin(), u.use.end(), t) != u.use.end() ||
          std::find(u.def.begin(), u.def.end(), t) != u.def.end())
        return false;
    }
    return false;
  };
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in)) continue;
    if (is_send(in) && in.args.size() >= 2 && reads_locals.count(sym_at(irep, in.args[1], in.pc)) != 0) return out;
    const RegUse u = reg_use(in);
    if (u.all) return out;
    for (unsigned r : u.use) {
      if (sites.count(r) == 0) continue;
      const bool query = in.op == mrb::OP_MOVE && in.args.at(1) == r && in.args[0] >= irep.nlocals && query_at(i, in.args[0]);
      if (!query) bad.insert(r);
    }
  }
  for (const auto &e : sites) {
    if (bad.count(e.first) == 0) out.insert(e.second.begin(), e.second.end());
  }
  return out;
}

// A method number whose function honors a request for array arguments as values: a body lowered as a method (not an
// accessor, a define_method or a run-time accessor body, or a pruned one) with qualifying parameters.
const VargsBody *vargs_method(Shared &sh, int m) {
  if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr) return nullptr;
  if (m == sh.dm_id || m == sh.dyn_reader || m == sh.dyn_writer || sh.accessors.count(m) != 0) return nullptr;
  if (sh.pruned.count(sh.methods[m]) != 0) return nullptr;
  const VargsBody &vb = vargs_body(sh, *sh.methods[m]);
  return vb.caps.empty() ? nullptr : &vb;
}

// The arguments of a call in a method body that are the body's parameters passed on whole (vargs_body's passes): the
// parameter's slot holds the items when the caller fused it.
std::vector<VargsArg> vargs_passed_args(Shared &sh, const mrb::Irep &irep, const mrb::Insn &in, bool method) {
  std::vector<VargsArg> out;
  if (!method) return out;
  const VargsBody &vb = vargs_body(sh, irep);
  const auto it = vb.passes.find(in.pc);
  if (it == vb.passes.end()) return out;
  for (const auto &pp : it->second) {
    VargsArg arg;
    arg.pos = pp.first;
    arg.reg = in.args.at(0) + pp.first;
    arg.slot = "vargs" + std::to_string(pp.second);
    arg.param = static_cast<int>(pp.second);
    out.push_back(arg);
  }
  return out;
}

// The self calls of irep that pass literal arrays as runs of values. A blockless SSEND of n positional arguments (1 to 14,
// no keywords) whose argument R[a+pos] is a temporary that an ARRAY or ARRAY2 of 1 to kVargsCap items wrote, in
// straight-line code before it (plain: no jump lands after the ARRAY, no protected region starts there) whose
// instructions neither read nor write R[a+pos] and do not jump. The positions fused are the largest set some method of
// the name takes (vargs_body); the site asks the methods that take all of them. The ARRAY copies its items to a slot of
// the caller ("vitems" and its pc) instead of making the array; R[a+pos] is nil. A callee's registers start at R[a] (the
// VM's frame of the call overlaps the caller's), so mrbc never reads an argument register after the call.
VargsSites vargs_sites(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                       const std::function<bool(std::size_t, std::size_t)> &plain, bool method) {
  VargsSites out;
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND) continue;
    // a parameter of this method passed on whole (vargs_pass): always handled, whatever the site's other arguments
    const std::vector<VargsArg> passed = vargs_passed_args(sh, irep, in, method);
    const unsigned a = in.args.at(0), n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
    if (k != 0 || n == 0 || n == 15) continue;
    auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end()) continue;
    std::vector<std::pair<int, const VargsBody *>> cands;
    for (int m : named->second) {
      if (const VargsBody *vb = vargs_method(sh, m)) cands.emplace_back(m, vb);
    }
    if (cands.empty()) continue;
    std::vector<VargsArg> found;
    for (unsigned pos = 1; pos <= n; ++pos) {
      const unsigned r = a + pos;
      if (r < irep.nlocals) continue;
      for (std::size_t j = idx; j-- > 0 && j + 24 >= idx;) {
        const mrb::Insn &m = insns[j];
        if (ext_prefix(m)) continue;
        const unsigned items = m.op == mrb::OP_ARRAY ? m.args.at(1) : m.op == mrb::OP_ARRAY2 ? m.args.at(2) : 0;
        if ((m.op == mrb::OP_ARRAY || m.op == mrb::OP_ARRAY2) && m.args[0] == r) {
          bool straight = items >= 1 && items <= kVargsCap;
          for (std::size_t q = j + 1; straight && q <= idx; ++q) straight = plain(m.pc, insns[q].pc);
          if (straight) found.push_back({pos, r, items, j, "vitems" + std::to_string(m.pc)});
          break;
        }
        const RegUse u = reg_use(m);
        const bool jumps = m.op == mrb::OP_JMP || m.op == mrb::OP_JMPIF || m.op == mrb::OP_JMPNOT ||
                           m.op == mrb::OP_JMPNIL || m.op == mrb::OP_JMPUW;
        if (u.all || jumps || m.args.empty() || m.args[0] == r ||
            std::find(u.use.begin(), u.use.end(), r) != u.use.end() ||
            std::find(u.def.begin(), u.def.end(), r) != u.def.end())
          break;
      }
    }
    if (found.empty() && passed.empty()) continue;
    std::vector<VargsArg> best;
    for (const auto &cand : cands) {
      std::vector<VargsArg> take;
      bool all = true;
      for (const VargsArg &f : passed) all = all && cand.second->caps.count(f.pos) != 0;
      for (const VargsArg &f : found) {
        if (all && cand.second->caps.count(f.pos) != 0) take.push_back(f);
      }
      if (take.size() > best.size()) best = take;
    }
    if (best.empty() && passed.empty()) continue;
    VargsCall call;
    call.recv = in.op == mrb::OP_SEND;
    call.args = best;
    call.args.insert(call.args.end(), passed.begin(), passed.end());
    for (const auto &cand : cands) {
      bool all = true;
      for (const VargsArg &f : call.args) all = all && cand.second->caps.count(f.pos) != 0;
      if (all) call.ids.insert(cand.first);
    }
    for (const VargsArg &f : best) out.arrays[f.array_idx] = idx;
    out.calls[idx] = call;
  }
  return out;
}

// A fused ARRAY (vargs_sites) of R[src] .. R[src+n-1] into R[dst]: the items to the caller's slot, nil in R[dst].
bool emit_vargs_array(Ctx &c, const VargsSites &vs, std::size_t idx, unsigned dst, unsigned src) {
  const auto at = vs.arrays.find(idx);
  if (at == vs.arrays.end()) return false;
  for (const VargsArg &a : vs.calls.at(at->second).args) {
    if (a.array_idx != idx) continue;
    c.add_slot(a.slot, kV() * a.n);
    for (unsigned i = 0; i < a.n; ++i) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + a.slot + "\" " + num(static_cast<long long>(kV() * i)) + "))");
      c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
    }
    store_tag(c, c.reg(dst), kTagNil);
    return true;
  }
  return false;
}

// A fused call that the lowering did not pass to emit_method_branches (another path of SSEND: a builtin, the shared
// dispatcher's find_and_call, ...): the arrays are made in their registers at mark, the start of the call's code.
void emit_vargs_fallback(Ctx &c, const VargsSites &vs, std::size_t idx, std::streamoff mark, bool taken) {
  const auto it = vs.calls.find(idx);
  if (it == vs.calls.end() || taken) return;
  std::string add;
  for (const VargsArg &a : it->second.args) {
    if (a.vrest >= 0) {
      add += "  " + vrest_pass_make(a, c.reg(a.reg)) + "\n";
      continue;
    }
    if (a.param >= 0) {
      add += "  (eval (call void &\"mrbbc_vargs_make\" " + c.reg(a.reg) + " $\"" + a.slot + "\" " + c.vmask +
             " (const long " + num(1LL << a.param) + ")))\n";
      continue;
    }
    add += "  (eval (call void &\"mrbbc_ary_lit\" " + c.reg(a.reg) + " $\"" + a.slot + "\" (const long " + num(a.n) + ")))\n";
  }
  std::string s = c.body.str();
  s.insert(static_cast<std::size_t>(mark), add);
  c.body.str("");
  c.body << s;
}

// A SEND that vargs_sites fused, lowered by lower_send: its dispatch passes the site to emit_method_branches (begin), and
// end says whether it did; when it did not, emit_vargs_fallback makes the arrays.
void vargs_send_begin(Ctx &c, const VargsSites &vs, std::size_t idx) {
  const auto it = vs.calls.find(idx);
  c.vcall = it == vs.calls.end() ? nullptr : &it->second;
  c.vcall_taken = false;
}
bool vargs_send_end(Ctx &c) {
  c.vcall = nullptr;
  return std::exchange(c.vcall_taken, false);
}

// The callee's side (vargs_body): the mask of the positions its caller fused (root_frame's mrbbc_vargs_take), and for each
// qualifying parameter j a slot "vargs" j of its length (an Integer) and its first caps[j] items, nil past the length,
// which mrbbc_vargs_fill copies from the caller's slot when j was fused.
void emit_vargs_fill(Ctx &c, Shared &sh, const mrb::Irep &irep) {
  // (any body lowered as a method honors a request; vargs_method says which ones a call asks)
  if (c.kind != Kind::Method) return;
  const VargsBody &vb = vargs_body(sh, irep);
  if (vb.caps.empty()) return;
  c.vmask = c.fresh();
  for (const auto &e : vb.caps) {
    const std::string slot = "vargs" + std::to_string(e.first);
    c.add_slot(slot, kV() * (1 + e.second));
    const std::string t = c.fresh(), h = c.fresh();
    c.line("(let " + t + " long (and long " + c.vmask + " (const long " + num(1LL << e.first) + ")))");
    c.line("(let " + h + " bool (ne long " + t + " (const long 0)))");
    c.line("(if " + h + " (then (eval (call void &\"mrbbc_vargs_fill\" $\"" + slot + "\" (const long " + num(e.first) +
           ") (const long " + num(e.second) + ")))))");
  }
}

// A GETIDX or GETIDX0 of a qualifying parameter's item (vargs_body's uses): when the caller fused the parameter, its
// slot's item (a constant index in the slot) or mrbbc_vargs_aref, then a jump past the GETIDX's own code. Returns the
// label the GETIDX's code ends with ("" for any other GETIDX).
std::string emit_vargs_getidx(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  if (c.vmask.empty()) return "";
  const VargsBody &vb = vargs_body(sh, irep);
  const auto it = vb.uses.find(in.pc);
  if (it == vb.uses.end()) return "";
  const VargsBody::Use &use = it->second;
  const unsigned cap = vb.caps.at(use.param);
  const std::string slot = "$\"vargs" + std::to_string(use.param) + "\"";
  const std::string own = "\"vn" + c.fresh().substr(1) + "\"", done = "\"vd" + c.fresh().substr(1) + "\"";
  const std::string t = c.fresh(), z = c.fresh();
  c.line("(let " + t + " long (and long " + c.vmask + " (const long " + num(1LL << use.param) + ")))");
  c.line("(let " + z + " bool (eq long " + t + " (const long 0)))");
  c.line("(if " + z + " (then (goto " + own + ")))");
  const std::string dst = c.reg(in.args.at(0));
  if (use.konst && use.k >= 0) {
    if (use.k < static_cast<long long>(cap)) {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr unsigned_char) (offset " + slot + " " + num(static_cast<long long>(kV()) * (1 + use.k)) + "))");
      c.line("(copy " + vsize() + " " + dst + " " + p + ")");
    } else {
      store_tag(c, dst, kTagNil);
    }
  } else {
    c.line("(eval (call void &\"mrbbc_vargs_aref\" " + dst + " " + slot + " " + c.reg(in.args.at(0) + 1) + "))");
  }
  c.line("(goto " + done + ")");
  c.line("(label " + own + ")");
  return done;
}

// The nil stores of an irep (live_clears), by pc: `fall` before the instruction at pc, on the fall-through from the one
// before it; `taken` on the jump edge of the JMP, JMPIF, JMPNOT or JMPNIL at pc. Empty when the irep is not handled.
struct LiveClears {
  std::map<std::size_t, std::vector<unsigned>> fall, taken;
};

// Where the nil stores go. Liveness (backward) gives the dead registers at each pc; a forward pass tracks the registers that
// may hold an object (held: written by an instruction whose ptr is set, or a MOVE of such a register, and not cleared
// since). An edge of the CFG into pc clears the held registers that are dead at pc and that a call after pc would still find
// there (exposed, below), where a store is cheap and useful:
//   - edges into a pc that a jump lands on (the start of a loop or of the code after it, an arm of an if), and fall-throughs
//     in straight-line code where a local variable (a register below nlocals) dies: a temporary dies at nearly every
//     instruction and is written again soon, a local can keep a large object for the rest of the function;
//   - not an edge inside the innermost loop that holds both ends (a store there runs on every iteration): the stores of a
//     loop are made once, on the edges that enter it and leave it.
// A register is never cleared when something else may read it: register 0 (self), the registers past the irep's nregs (the
// lowering's working space), and, in a frame that its closures keep (heap), the registers that a block in the irep's
// subtree reads or writes (GETUPVAR, SETUPVAR) and the parameters and the block (a block's yield, zsuper's ARGARY and
// BLKPUSH read those of their method's frame). An irep with a catch table is left alone (its handlers read registers after
// a raise from any pc of a protected region, and its regions run in functions of their own).
LiveClears live_clears(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, bool heap) {
  LiveClears out;
  if (!g_live_roots || !irep.catches.empty() || insns.empty()) return out;
  const unsigned N = irep.nregs;
  const std::size_t n = insns.size();
  if (N < 2) return out;
  using Set = std::vector<bool>;
  auto unite = [](Set &a, const Set &b) {
    bool changed = false;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (b[i] && !a[i]) a[i] = changed = true;
    }
    return changed;
  };
  std::map<std::size_t, std::size_t> at;  // pc -> index; the iseq end is n
  for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
  at[irep.iseq.size()] = n;
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  // the CFG: each instruction's successors; kind 0 is the fall-through, 1 the jump of a JMP or a conditional jump, 2 any other
  struct Edge { std::size_t to; int kind; };
  std::vector<std::vector<Edge>> succ(n);
  std::vector<RegUse> uses(n);
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    uses[i] = reg_use(in);
    // the registers past nregs are never cleared, so their liveness is not needed
    auto inside = [N](std::vector<unsigned> &v) { v.erase(std::remove_if(v.begin(), v.end(), [N](unsigned r) { return r >= N; }), v.end()); };
    inside(uses[i].use);
    inside(uses[i].def);
    auto edge = [&](std::size_t pc, int kind) {
      const auto it = at.find(pc);
      if (it == at.end()) throw std::runtime_error("malformed: an edge to pc " + std::to_string(pc) + ", not an instruction");
      succ[i].push_back({it->second, kind});
    };
    const std::size_t next = i + 1 < n ? insns[i + 1].pc : irep.iseq.size();
    switch (in.op) {
      case mrb::OP_JMP: edge(jump_target(in, s16(in.args.at(0))), 1); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
        edge(next, 0);
        edge(jump_target(in, s16(in.args.at(1))), 1);
        break;
      case mrb::OP_RETURN: case mrb::OP_RETURN_BLK: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE:
      case mrb::OP_RETFALSE: case mrb::OP_BREAK: case mrb::OP_ERR: case mrb::OP_STOP:
        break;
      case mrb::OP_ENTER:
        // the entries of the optional parameters: the JMPs after it and the instruction past them (landing_pcs)
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc, 2);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      case mrb::OP_JMPUW:  // only with a catch table
        return out;
      default: edge(next, 0); break;
    }
  }
  // liveness: live[i] is the registers live before instruction i (live[n], the end, is empty)
  std::vector<Set> live(n + 1, Set(N, false));
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      Set s(N, false);
      for (const Edge &e : succ[i]) unite(s, live[e.to]);
      for (unsigned r : uses[i].def) {
        if (r < N) s[r] = false;
      }
      if (uses[i].all) s.assign(N, true);
      for (unsigned r : uses[i].use) s[r] = true;
      if (unite(live[i], s)) changed = true;
    }
  }
  // exposed[i]: the registers whose value before instruction i a call (a send, super, a block call, an opcode reg_use does not
  // model) reaches before anything writes them: a collection inside that call would mark them. Clearing any other register
  // frees nothing that the next write would not (an operator's slow path may allocate too, but runs no program code).
  auto heavy = [&](std::size_t i) {
    switch (insns[i].op) {
      case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB: case mrb::OP_SEND0: case mrb::OP_SSEND0:
      case mrb::OP_SUPER: case mrb::OP_BLKCALL:
        return true;
      default:
        return uses[i].all;
    }
  };
  std::vector<Set> exposed(n + 1, Set(N, false));
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      Set s(N, false);
      if (heavy(i)) {
        s.assign(N, true);
      } else {
        for (const Edge &e : succ[i]) unite(s, exposed[e.to]);
        for (unsigned r : uses[i].def) s[r] = false;
      }
      if (unite(exposed[i], s)) changed = true;
    }
  }
  // the registers a store may clear
  Set clearable(N, true);
  clearable[0] = false;
  if (heap) {
    Params p;
    const long last = body_params(irep, p) ? p.block_slot() : 1;
    for (long r = 1; r <= last && r < static_cast<long>(N); ++r) clearable[r] = false;
    std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &body) {
      for (const mrb::Irep &child : body.reps) {
        for (const mrb::Insn &in : mrb::decode_iseq(child)) {
          if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.at(1) < N) clearable[in.args[1]] = false;
        }
        scan(child);
      }
    };
    scan(irep);
  }
  // loops: the natural loop of each back edge (a jump to the same or an earlier pc), and the innermost one of each instruction
  std::vector<std::set<std::size_t>> loops;
  std::vector<std::vector<std::size_t>> pred(n);
  for (std::size_t j = 0; j < n; ++j) {
    for (const Edge &f : succ[j]) {
      if (f.to < n) pred[f.to].push_back(j);
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (const Edge &e : succ[i]) {
      if (e.to == n || e.to > i) continue;
      std::set<std::size_t> body = {e.to, i};
      std::vector<std::size_t> work = {i};
      while (!work.empty()) {
        const std::size_t b = work.back();
        work.pop_back();
        if (b == e.to) continue;
        for (std::size_t p : pred[b]) {
          if (body.insert(p).second) work.push_back(p);
        }
      }
      loops.push_back(std::move(body));
    }
  }
  std::vector<long> inner(n + 1, -1);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t l = 0; l < loops.size(); ++l) {
      if (loops[l].count(i) != 0 && (inner[i] < 0 || loops[l].size() < loops[inner[i]].size())) inner[i] = static_cast<long>(l);
    }
  }
  // which edges clear, and the registers each clears from held (forward to a fixed point)
  auto clears = [&](std::size_t i, const Edge &e) {
    if (e.to == n || e.kind == 2 || (inner[i] >= 0 && inner[i] == inner[e.to])) return false;
    return true;
  };
  auto edge_regs = [&](std::size_t i, const Edge &e, const Set &held) {
    std::vector<unsigned> regs;
    if (!clears(i, e)) return regs;
    const bool locals_only = e.kind == 0 && landing.count(insns[e.to].pc) == 0;
    for (unsigned r = 0; r < N; ++r) {
      if (held[r] && clearable[r] && !live[e.to][r] && exposed[e.to][r] && (!locals_only || r < irep.nlocals)) regs.push_back(r);
    }
    return regs;
  };
  std::vector<Set> held_in(n + 1, Set(N, false)), held_out(n, Set(N, false));
  for (unsigned r = 0; r < irep.nlocals && r < N; ++r) held_in[0][r] = true;  // the parameters the prologue bound
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = 0; i < n; ++i) {
      Set h = held_in[i];
      const RegUse &u = uses[i];
      if (u.all) {
        h.assign(N, true);
      } else if (insns[i].op == mrb::OP_MOVE) {
        if (insns[i].args[0] < N) h[insns[i].args[0]] = insns[i].args[1] < N && h[insns[i].args[1]];
      } else {
        for (unsigned r : u.def) {
          if (r < N) h[r] = u.ptr;
        }
        // a call's arguments, a multiple assignment's targets: written by the runtime too (working space)
        if (u.ptr) {
          for (unsigned r : u.use) h[r] = h[r] || r != 0;
        }
      }
      if (h != held_out[i]) {
        held_out[i] = h;
        changed = true;
      }
      for (const Edge &e : succ[i]) {
        if (e.to == n) continue;
        Set t = held_out[i];
        for (unsigned r : edge_regs(i, e, held_out[i])) t[r] = false;
        if (unite(held_in[e.to], t)) changed = true;
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (const Edge &e : succ[i]) {
      std::vector<unsigned> regs = edge_regs(i, e, held_out[i]);
      if (regs.empty()) continue;
      if (e.kind == 0) out.fall[insns[e.to].pc] = regs;
      else out.taken[insns[i].pc] = regs;
    }
  }
  return out;
}

// --trace-reflection: the reflective call sites (kTracedReflection) of each method body, its blocks and their blocks, by their
// irep and pc (Shared::reflect_sites). A child irep that is a method body of its own (a def in the body) has its own sites.
void trace_reflection_sites(Shared &sh) {
  std::function<void(const mrb::Irep &, int, const std::string &)> walk = [&](const mrb::Irep &irep, int id,
                                                                            const std::string &path) {
    for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
      if (in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB && in.op != mrb::OP_SSEND && in.op != mrb::OP_SSENDB) continue;
      if ((in.args.at(2) & 0x0fu) == 0) continue;  // no name argument (n = 0; keywords only)
      if (kTracedReflection.count(sym_at(irep, in.args.at(1), in.pc)) != 0) sh.reflect_sites[{&irep, in.pc}] = {id, path};
    }
    for (std::size_t i = 0; i < irep.reps.size(); ++i) {
      if (sh.method_ids.count(&irep.reps[i]) != 0) continue;
      walk(irep.reps[i], id, path.empty() ? std::to_string(i) : path + "." + std::to_string(i));
    }
  };
  for (const auto &body : sh.method_ids) walk(*body.first, body.second, "");
}

// The report of a reflective site (Shared::reflect_sites) before its call: the name argument R[a+1] (n = 15: the Array of the
// splatted arguments, whose first element is the name) goes to mrbbc_world_site with the site.
void emit_reflect_site(Ctx &c, Shared &sh, const mrb::Irep &irep, const mrb::Insn &in) {
  auto it = sh.reflect_sites.find({&irep, in.pc});
  if (it == sh.reflect_sites.end()) return;
  const unsigned a = in.args.at(0), n = in.args.at(2) & 0x0fu;
  c.line("(eval (call void &\"mrbbc_world_site\" (const int " + num(it->second.first) + ") @\"" +
         symbol_data(sh, it->second.second) + "\" (const long " + num(static_cast<long long>(in.pc)) + ") @\"" +
         symbol_data(sh, sym_at(irep, in.args.at(1), in.pc)) + "\" " + c.reg(a + 1) + " (const int " + num(n == 15 ? 1 : 0) +
         ")))");
}

// Objects that do not escape (docs/notes/mrbbc-pathb.md, "Objects that do not escape"; MMC's escape analysis, plan item 3 of
// mrbbc-miura-survey.md). A method body keeps, per register, a flag that says the register holds an instance the body owns:
// one a new site made (esc_new_fast) or one a method it called made and handed back (mrbbc_esc_ret, mrbbc_esc_take), that
// no other code has seen. Where such an instance dies after a call (its register is written by the call or dead after it,
// and no live register may hold it), mrbbc_obj_dead puts it in its class's pool, and the next simple new of the class takes
// it back (mrbbc_new_simple). The world stays open:
//   - a call that is passed an owned instance (or a parameter the body was passed) knows the method only at run time: the
//     site's hook (esc_send_hook) tests the number the lookup found against the methods whose bodies keep nothing of what
//     they are passed (EscSummary::keeps) and the accessors; any other method (a redefinition, a method_missing, a builtin,
//     a native one) clears the flags of what it was given, and bumps the escape epoch for a parameter (the body's caller
//     owns it);
//   - every other use that may let a value out (a store, a return of a parameter, an operator, a block call, ...) clears
//     the flags before it runs, and makes a parameter one the body may keep;
//   - an owner reads the epoch when it starts (e0) and reuses nothing once it moved (mrbbc_obj_dead compares).
// Only method bodies with no block, no catch table, no heap frame and no opcode outside esc_flow's list are analyzed.

constexpr std::uint64_t kEscBorrowed = 0xFFFFu;  // bits 0..15: the parameters a body was passed (0 is self)
constexpr unsigned kEscFirstOwned = 16;          // bits 16..63: the instances a body made or was handed, by site

// An initialize that only sets instance variables from its required parameters: ENTER, then MOVEs and SETIVs of parameters
// (each name once, at most 8), and a RETURN at the end. The fast new (mrbbc_new_simple) sets them itself.
bool simple_init(const mrb::Irep &body, SimpleInit &si) {
  Params p;
  if (!body.catches.empty() || !body.reps.empty() || !body_params(body, p)) return false;
  if (p.opt != 0 || p.rest != 0 || p.post != 0 || p.kd != 0 || p.blk || p.noblock || p.req > 15) return false;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  std::map<std::uint32_t, unsigned> holds;  // a register -> the parameter it holds (0-based)
  for (long r = 1; r <= p.req; ++r) holds[static_cast<std::uint32_t>(r)] = static_cast<unsigned>(r - 1);
  si = SimpleInit{};
  si.nparams = static_cast<unsigned>(p.req);
  std::set<std::string> seen;
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (ext_prefix(in) || in.op == mrb::OP_NOP) continue;
    if (in.op == mrb::OP_MOVE) {
      const auto it = holds.find(in.args.at(1));
      if (it == holds.end()) holds.erase(in.args.at(0));
      else holds[in.args.at(0)] = it->second;
    } else if (in.op == mrb::OP_SETIV) {
      const auto it = holds.find(in.args.at(0));
      const std::string &name = sym_at(body, in.args.at(1), in.pc);
      if (it == holds.end() || !seen.insert(name).second) return false;
      si.names.push_back(name);
      si.idx.push_back(it->second);
    } else if (in.op == mrb::OP_RETURN) {
      return i + 1 == insns.size() && si.names.size() <= 8;
    } else {
      return false;
    }
  }
  return false;
}

bool esc_has_sinit(const Shared &sh, unsigned n) {
  for (const auto &e : sh.sinits) {
    if (e.second.nparams == n) return true;
  }
  return false;
}

// A call site's shape: a send of R[a] (R0 for a self send) with n positional arguments, no keywords, no splat and no block,
// that the lowering dispatches by the lookup's method number (guarded), or a new of a class (fresh).
struct EscCall {
  bool guarded = false, fresh = false, self = false;
  unsigned a = 0, n = 0;
  std::string name;
};

EscCall esc_call(const mrb::Irep &irep, const mrb::Insn &in) {
  EscCall e;
  const bool self = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0;
  if (!self && in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0) return e;
  const bool has_c = in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND;
  const unsigned n = has_c ? (in.args.at(2) & 0x0f) : 0, k = has_c ? (in.args.at(2) >> 4) : 0;
  if (k != 0 || n == 15) return e;
  e.self = self;
  e.a = in.args.at(0);
  e.n = n;
  e.name = sym_at(irep, in.args.at(1), in.pc);
  if (e.name == "new") e.fresh = true;
  else e.guarded = true;
  return e;
}

// The dataflow of a body (esc_flow): before each instruction, the sources each register may hold (the parameters it was
// passed, kEscBorrowed, and the instances of the sites that make or hand back one, bit[i]), and the registers live there.
struct EscFlow {
  bool ok = false;
  unsigned N = 0;
  std::vector<mrb::Insn> insns;
  std::vector<std::vector<std::uint64_t>> in;
  std::vector<std::vector<bool>> live;  // live before instruction i; index n (the end) is empty
  std::vector<std::vector<std::size_t>> succ;
  std::vector<int> bit;                 // the source bit of instruction i (its R[a]), or -1
  std::vector<EscCall> call;
  std::uint64_t leaked = 0;             // the parameters some use lets out
  bool producer = false;
  std::vector<bool> live_out(std::size_t i) const {
    std::vector<bool> s(N, false);
    for (std::size_t j : succ[i]) {
      for (unsigned r = 0; r < N; ++r) s[r] = s[r] || live[j][r];
    }
    return s;
  }
};

// The registers whose value a use may let out (a store, an operator that may call the program, a call that is not a
// guarded one): every register it reads for the opcodes esc_flow models, R0 only where it is passed (SSEND*, SUPER). The
// guarded calls, the moves and the reads of self's ivars or of a truth value let nothing out.
std::vector<unsigned> esc_leaks(const mrb::Insn &in, const EscCall &call) {
  std::vector<unsigned> out;
  const std::vector<std::uint32_t> &x = in.args;
  switch (in.op) {
    case mrb::OP_MOVE: case mrb::OP_LOADSELF: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
    case mrb::OP_RETURN: case mrb::OP_RETSELF:
      return out;
    case mrb::OP_SETGV: case mrb::OP_SETSV: case mrb::OP_SETIV: case mrb::OP_SETCV: case mrb::OP_SETCONST:
      out.push_back(x[0]);
      return out;
    case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: {
      if (call.guarded) return out;
      const RegUse u = reg_use(in);
      for (unsigned r : u.use) {
        if (r != 0 || x[0] == 0) out.push_back(r);
      }
      return out;
    }
    default: {
      if (call.guarded) return out;
      const RegUse u = reg_use(in);
      const bool self_passed = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB ||
                               in.op == mrb::OP_SUPER;
      for (unsigned r : u.use) {
        if (r != 0 || self_passed) out.push_back(r);
      }
      return out;
    }
  }
}

// Whether esc_flow models the opcode (its reads and writes, esc_leaks's uses); a body with any other is not analyzed.
bool esc_modeled(int op) {
  switch (op) {
    case mrb::OP_NOP: case mrb::OP_ENTER: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_MOVE:
    case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0:
    case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5:
    case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
    case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_GETGV:
    case mrb::OP_SETGV: case mrb::OP_GETSV: case mrb::OP_SETSV: case mrb::OP_GETIV: case mrb::OP_SETIV: case mrb::OP_GETCV:
    case mrb::OP_SETCV: case mrb::OP_GETCONST: case mrb::OP_SETCONST: case mrb::OP_GETIDX: case mrb::OP_GETIDX0:
    case mrb::OP_SETIDX: case mrb::OP_JMP: case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL: case mrb::OP_SSEND:
    case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SUPER:
    case mrb::OP_RETURN: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
    case mrb::OP_ADD: case mrb::OP_ADDI: case mrb::OP_SUB: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
    case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
    case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_AREF: case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_STRCAT:
    case mrb::OP_HASH: case mrb::OP_RANGE_INC: case mrb::OP_RANGE_EXC: case mrb::OP_FSTRING:
      return true;
    default:
      return false;
  }
}

// The registers an instruction may write, for the flags (a register a flag is kept for must be cleared by any write): a
// call writes R[a] and may write any register after it (a multi_ret spread, the working space), ADDILV and SUBILV their
// working space too; the others their one destination (reg_use's).
std::vector<unsigned> esc_writes(const mrb::Insn &in, unsigned N) {
  std::vector<unsigned> out;
  const std::vector<std::uint32_t> &x = in.args;
  switch (in.op) {
    case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB: case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB:
    case mrb::OP_SUPER:
      for (unsigned r = x[0]; r < N; ++r) out.push_back(r);
      return out;
    case mrb::OP_ADDILV: case mrb::OP_SUBILV:
      out.push_back(x[0]);
      out.push_back(x[1]);
      out.push_back(x[1] + 1);
      return out;
    default:
      return reg_use(in).def;
  }
}

// Whether a guarded call of name may give an instance its method owns (a producer body among the methods of the name).
std::vector<int> esc_producers(const Shared &sh, const std::string &name) {
  std::vector<int> out;
  auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return out;
  for (int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.accessors.count(m) != 0 ||
        sh.pruned.count(sh.methods[m]) != 0)
      continue;
    auto e = sh.esc.find(sh.methods[m]);
    if (e != sh.esc.end() && e->second.ok && e->second.producer) out.push_back(m);
  }
  return out;
}

// The parameter positions a body may be given without letting them out: self, and its positional parameters when it has
// only required and optional ones.
std::uint64_t esc_param_bits(const mrb::Irep &irep) {
  Params p;
  std::uint64_t bits = 1;
  if (!body_params(irep, p) || p.rest != 0 || p.post != 0 || p.kd != 0) return bits;
  for (long r = 1; r <= p.req + p.opt && r < 16; ++r) bits |= std::uint64_t{1} << r;
  return bits;
}

EscFlow esc_flow(const Shared &sh, const mrb::Irep &irep, std::uint64_t params) {
  EscFlow f;
  if (!irep.catches.empty() || !irep.reps.empty() || sh.pruned.count(&irep) != 0) return f;
  f.insns = mrb::decode_iseq(irep);
  const std::vector<mrb::Insn> &insns = f.insns;
  const std::size_t n = insns.size();
  const unsigned N = irep.nregs;
  f.N = N;
  if (n == 0 || N == 0) return f;
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
  at[irep.iseq.size()] = n;
  f.succ.assign(n, {});
  f.bit.assign(n, -1);
  f.call.assign(n, EscCall{});
  unsigned next_bit = kEscFirstOwned;
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    if (!esc_modeled(in.op) || (in.op == mrb::OP_ENTER && in.pc != 0)) return f;
    f.call[i] = esc_call(irep, in);
    const EscCall &cl = f.call[i];
    // the sources: a new of a simple initializer's arity, a guarded call of a name with a producer
    const bool source = (cl.fresh && esc_has_sinit(sh, cl.n)) || (cl.guarded && !esc_producers(sh, cl.name).empty());
    if (source && next_bit < 64 && cl.a < N) f.bit[i] = static_cast<int>(next_bit++);
    auto edge = [&](std::size_t pc) {
      const auto it = at.find(pc);
      if (it == at.end()) throw std::runtime_error("malformed: an edge to pc " + std::to_string(pc) + ", not an instruction");
      f.succ[i].push_back(it->second);
    };
    const std::size_t next = i + 1 < n ? insns[i + 1].pc : irep.iseq.size();
    switch (in.op) {
      case mrb::OP_JMP: edge(jump_target(in, s16(in.args.at(0)))); break;
      case mrb::OP_JMPIF: case mrb::OP_JMPNOT: case mrb::OP_JMPNIL:
        edge(next);
        edge(jump_target(in, s16(in.args.at(1))));
        break;
      case mrb::OP_RETURN: case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE:
        break;
      case mrb::OP_ENTER:
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
        break;
      default: edge(next); break;
    }
    for (std::uint32_t r : reg_use(in).use) {
      if (r >= N) return f;
    }
  }
  // the sources, forward to a fixpoint (a join is the union)
  f.in.assign(n + 1, std::vector<std::uint64_t>(N, 0));
  for (unsigned r = 0; r < N && r < 16; ++r) {
    if ((params >> r) & 1) f.in[0][r] = std::uint64_t{1} << r;
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = 0; i < n; ++i) {
      const mrb::Insn &in = insns[i];
      std::vector<std::uint64_t> s = f.in[i];
      const std::vector<std::uint32_t> &x = in.args;
      if (in.op == mrb::OP_MOVE) {
        if (x[0] < N && x[1] < N) s[x[0]] = f.in[i][x[1]];
      } else if (in.op == mrb::OP_LOADSELF) {
        s[x[0]] = f.in[i][0];
      } else if (f.call[i].guarded || f.call[i].fresh) {
        s[x[0]] = f.bit[i] >= 0 ? std::uint64_t{1} << f.bit[i] : 0;  // the registers after it keep what they may hold
      } else if (in.op == mrb::OP_SENDB || in.op == mrb::OP_SSENDB || in.op == mrb::OP_SUPER || in.op == mrb::OP_SEND ||
                 in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0) {
        s[x[0]] = 0;
      } else if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) {
        s[x[0]] = 0;
      } else {
        for (unsigned r : reg_use(in).def) {
          if (r < N) s[r] = 0;
        }
      }
      for (std::size_t j : f.succ[i]) {
        for (unsigned r = 0; r < N; ++r) {
          const std::uint64_t u = f.in[j][r] | s[r];
          if (u != f.in[j][r]) {
            f.in[j][r] = u;
            changed = true;
          }
        }
      }
    }
  }
  // liveness, backward (reg_use's reads; a call reads its block register too, to be safe)
  f.live.assign(n + 1, std::vector<bool>(N, false));
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = n; i-- > 0;) {
      std::vector<bool> s = f.live_out(i);
      const RegUse u = reg_use(insns[i]);
      for (unsigned r : u.def) {
        if (r < N) s[r] = false;
      }
      for (unsigned r : u.use) s[r] = true;
      for (unsigned r = 0; r < N; ++r) {
        if (s[r] && !f.live[i][r]) {
          f.live[i][r] = true;
          changed = true;
        }
      }
    }
  }
  // what the uses let out, and what the returns give
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    for (unsigned r : esc_leaks(in, f.call[i])) {
      if (r < N) f.leaked |= f.in[i][r] & kEscBorrowed;
    }
    if (in.op == mrb::OP_RETURN) {
      f.leaked |= f.in[i][in.args[0]] & kEscBorrowed;
      if ((f.in[i][in.args[0]] & ~kEscBorrowed) != 0) f.producer = true;
    }
    if (in.op == mrb::OP_RETSELF) f.leaked |= f.in[i][0] & kEscBorrowed;
    // a call's operands at the positions a guarded call passes (self, then the arguments) are handled at run time; a
    // guarded call's R0 is not passed unless it is a self send
    (void)in;
  }
  f.ok = true;
  return f;
}

// The summaries of the program's method bodies (before any is lowered): the parameters each keeps, and the producers (a
// least fixpoint: a body is one when a return may give an instance it made or a producer it called handed it).
void esc_prepare(Shared &sh) {
  // a module (g_module_mode) sees neither the other modules' methods nor the overrides defined after it, and its method
  // numbers start at g_method_base: no summaries, so every object escapes
  if (g_module_mode) return;
  auto named = sh.methods_named.find("initialize");
  if (named != sh.methods_named.end()) {
    for (int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || sh.accessors.count(m) != 0 ||
          sh.pruned.count(sh.methods[m]) != 0)
        continue;
      SimpleInit si;
      if (simple_init(*sh.methods[m], si)) sh.sinits[m] = si;
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (const mrb::Irep *body : sh.methods) {
      if (body == nullptr) continue;
      const std::uint64_t params = esc_param_bits(*body);
      const EscFlow f = esc_flow(sh, *body, params);
      EscSummary s;
      s.ok = f.ok;
      if (f.ok) {
        for (unsigned p = 0; p < 16; ++p) {
          if (((params & ~f.leaked) >> p) & 1) s.keeps.insert(p);
        }
        s.producer = f.producer;
      }
      EscSummary &old = sh.esc[body];
      if (old.ok != s.ok || old.producer != s.producer || old.keeps != s.keeps) changed = true;
      old = s;
    }
  }
}

// The table of the simple initializers (mrbbc_sinits) that new sites read: per initialize a descriptor "id count i0 i1 ..."
// and its count names (the SETIVs' symbols), then an empty descriptor.
void esc_sinit_data(Shared &sh) {
  std::vector<std::string> items;
  for (const auto &e : sh.sinits) {
    std::string d = std::to_string(e.first) + " " + std::to_string(e.second.names.size());
    for (unsigned i : e.second.idx) d += " " + std::to_string(i);
    const std::string item = "mrbbc_sinitd" + std::to_string(e.first);
    add_data(sh, item, d);
    items.push_back(item);
    for (const std::string &name : e.second.names) items.push_back(symbol_data(sh, name));
  }
  add_data(sh, "mrbbc_sinitend", "");
  items.push_back("mrbbc_sinitend");
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  sh.data << "(global \"mrbbc_sinits\" (const (array " << items.size() << " (ptr char))) " << items.size() * pb << " " << pb
          << " (static) (init";
  for (std::size_t i = 0; i < items.size(); ++i) sh.data << " (addr " << i * pb << " (ptr char) @\"" << items[i] << "\" 0)";
  sh.data << "))\n";
}

// A call site of the plan (esc_plan): its shape, the methods that keep what it passes (safe) and those that hand back an
// instance they own (prod), the code that runs when the lookup found another (unsafe), and the IR bools the hooks set.
struct EscSite {
  EscCall call;
  std::vector<int> safe, prod;
  bool tracked = false;     // an operand may hold a tracked value: the hook tests safe
  std::string unsafe;       // flags cleared and the epoch bumped (IR lines)
  std::string safe_var, prod_var, new_var;
};

// A body's plan: the flags (own, by register), the epoch at its start (e0), and the code before and after each instruction.
struct EscPlan {
  std::map<unsigned, std::string> own;
  std::string e0, prologue;
  std::map<std::size_t, std::string> pre, post;  // by instruction index
  std::map<std::size_t, EscSite> sites;           // by pc
};

// Wider Float returns (docs/notes/mrbbc-pathb.md, "Wider Float returns"; flt_ret_wide): in a method that may give its Float
// (flt_ret) and has no catch table, a RETURN of a temporary that a jump lands on is lowered in place at the JMPs to it and at
// the end of the instruction that falls into it, when an unboxed value reaches them, so each path gives its own double. A
// RETURN with code of esc_plan's around it is not folded.
struct FretFold {
  const std::vector<mrb::Insn> &insns;
  const mrb::Irep &irep;
  const std::set<std::size_t> &landing;
  bool on;
  std::map<std::size_t, std::size_t> at;  // the index of a pc
  FretFold(const std::vector<mrb::Insn> &i, const mrb::Irep &ir, const std::set<std::size_t> &l, bool o)
      : insns(i), irep(ir), landing(l), on(o && ir.catches.empty()) {
    for (std::size_t k = 0; on && k < insns.size(); ++k) at[insns[k].pc] = k;
  }
  // the RETURN's register + 1 when insns[k] is a RETURN of a temporary that may be folded, else 0
  unsigned ret(std::size_t k, const EscPlan *esc) const {
    if (!on || k >= insns.size() || insns[k].op != mrb::OP_RETURN || insns[k].args.at(0) < irep.nlocals) return 0;
    if (esc != nullptr && (esc->pre.count(k) != 0 || esc->post.count(k) != 0)) return 0;
    return insns[k].args.at(0) + 1;
  }
  // insns[j] is a JMP to such a RETURN
  unsigned jump(std::size_t j, const EscPlan *esc) const {
    if (!on || j >= insns.size() || insns[j].op != mrb::OP_JMP || insns[j].ext != 0) return 0;
    const auto t = at.find(jump_target(insns[j], s16(insns[j].args.at(0))));
    return t == at.end() ? 0 : ret(t->second, esc);
  }
  // insns[j] is such a RETURN that a jump lands on, and insns[j - 1] falls into it
  unsigned fall(std::size_t j, const EscPlan *esc) const {
    if (!on || j == 0 || j >= insns.size() || landing.count(insns[j].pc) == 0) return 0;
    const int op = insns[j - 1].op;
    if (is_jump_op(op) || op == mrb::OP_RETURN || op == mrb::OP_RETURN_BLK || op == mrb::OP_RETSELF || op == mrb::OP_RETNIL ||
        op == mrb::OP_RETTRUE || op == mrb::OP_RETFALSE || op == mrb::OP_BREAK || op == mrb::OP_STOP || ext_prefix(insns[j - 1]))
      return 0;
    return ret(j, esc);
  }
};

std::string esc_set(const std::string &var, bool v) { return "(set " + var + " (const bool " + (v ? "1" : "0") + "))"; }

// The plan of a method body (empty when it is not analyzed or there is nothing to do). Slots and IR names come from oc.
EscPlan esc_plan(Shared &sh, const mrb::Irep &irep, Ctx &oc) {
  EscPlan plan;
  auto sum = sh.esc.find(&irep);
  if (sum == sh.esc.end() || !sum->second.ok || oc.heap || oc.kind != Kind::Method) return plan;
  std::uint64_t params = 0;
  for (unsigned p : sum->second.keeps) params |= std::uint64_t{1} << p;
  const EscFlow f = esc_flow(sh, irep, params);
  if (!f.ok) return plan;
  const unsigned N = f.N;
  const std::size_t n = f.insns.size();
  const bool producer = sum->second.producer;
  // the registers that may hold an owned instance get a flag
  for (std::size_t i = 0; i <= n; ++i) {
    for (unsigned r = 0; r < N; ++r) {
      if ((f.in[i][r] & ~kEscBorrowed) != 0 && plan.own.count(r) == 0) plan.own[r] = oc.fresh();
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    if (f.bit[i] >= 0 && plan.own.count(f.call[i].a) == 0) plan.own[f.call[i].a] = oc.fresh();
  }
  std::string decl;
  auto declare = [&](const std::string &v) { decl += "  (let " + v + " bool (const bool 0))\n"; };
  for (const auto &o : plan.own) declare(o.second);
  const bool owns = !plan.own.empty();
  if (owns || producer) {
    plan.e0 = oc.fresh();
    decl += "  (let " + plan.e0 + " long (call long &\"mrbbc_esc_epoch\"))\n";
  }
  // clears the flags of every register that may hold one of the owned sources in bits (before instruction i)
  auto clear_aliases = [&](std::size_t i, std::uint64_t bits, std::string &out) {
    bits &= ~kEscBorrowed;
    if (bits == 0) return;
    for (const auto &o : plan.own) {
      if ((f.in[i][o.first] & bits) != 0) out += "  " + esc_set(o.second, false) + "\n";
    }
  };
  bool any = false;
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = f.insns[i];
    const std::vector<std::uint32_t> &x = in.args;
    const EscCall &cl = f.call[i];
    std::string pre, post;
    // a use that may let a value out: its flags go first
    for (unsigned r : esc_leaks(in, cl)) {
      if (r < N) clear_aliases(i, f.in[i][r], pre);
    }
    // a literal array may do a later SEND or GETIDX's work here (the lowering's elided_pc): no flag survives it
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      for (const auto &o : plan.own) pre += "  " + esc_set(o.second, false) + "\n";
    }
    const std::vector<bool> out = f.live_out(i);
    std::vector<std::pair<std::string, std::string>> deaths;  // (the saved flag, the slot of the value)
    if (cl.guarded || cl.fresh) {
      EscSite site;
      site.call = cl;
      // the operands by position: self (R0 for a self send), then the arguments
      std::vector<unsigned> ops;
      ops.push_back(cl.self ? 0u : cl.a);
      for (unsigned k = 1; k <= cl.n; ++k) ops.push_back(cl.a + k);
      std::set<unsigned> positions;
      std::uint64_t borrowed = 0, owned = 0;
      for (unsigned p = 0; p < ops.size(); ++p) {
        const std::uint64_t b = ops[p] < N ? f.in[i][ops[p]] : 0;
        if (b != 0) positions.insert(p);
        borrowed |= b & kEscBorrowed;
        owned |= b & ~kEscBorrowed;
      }
      site.tracked = cl.guarded && !positions.empty();
      if (cl.guarded) {
        auto named = sh.methods_named.find(cl.name);
        if (named != sh.methods_named.end()) {
          for (int m : named->second) {
            if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.pruned.count(sh.methods[m]) != 0) continue;
            if (sh.methods[m] == nullptr) {
              // an accessor reads or writes an instance variable of its receiver; a writer's argument is stored
              auto acc = sh.accessors.find(m);
              if (acc != sh.accessors.end() && positions.size() <= 1 && (positions.empty() || *positions.begin() == 0))
                site.safe.push_back(m);
              continue;
            }
            auto e = sh.esc.find(sh.methods[m]);
            if (e == sh.esc.end() || !e->second.ok) continue;
            bool keeps = true;
            for (unsigned p : positions) keeps = keeps && e->second.keeps.count(p) != 0;
            if (keeps) site.safe.push_back(m);
          }
        }
        if (f.bit[i] >= 0) site.prod = esc_producers(sh, cl.name);
        // the values that die at the call: an owned operand that the call writes (R[a]) or that is dead after it, when no
        // register live after it may hold the same instance
        for (unsigned p = 0; p < ops.size(); ++p) {
          const unsigned r = ops[p];
          if (r >= N || plan.own.count(r) == 0) continue;
          const std::uint64_t mine = f.in[i][r] & ~kEscBorrowed;
          if (mine == 0 || (r != cl.a && out[r])) continue;
          bool alone = true;
          for (unsigned q = 0; q < N && alone; ++q) {
            if (q == r || !out[q]) continue;
            const std::uint64_t held = q == cl.a ? (f.bit[i] >= 0 ? std::uint64_t{1} << f.bit[i] : 0) : f.in[i][q];
            if ((held & mine) != 0) alone = false;
          }
          bool twice = false;
          for (unsigned pq = 0; pq < p; ++pq) twice = twice || ops[pq] == r;
          if (!alone || twice) continue;
          const std::string flag = oc.fresh(), slot = "escv" + std::to_string(in.pc) + "_" + std::to_string(r);
          declare(flag);
          oc.add_slot(slot, kV());
          pre += "  (copy " + vsize() + " $\"" + slot + "\" " + oc.reg(r) + ")\n";
          pre += "  (set " + flag + " " + plan.own.at(r) + ")\n";
          deaths.emplace_back(flag, slot);
        }
        // what a call of another method does: the owned operands' flags (and the saved ones) cleared, the epoch bumped for
        // a parameter
        if (site.tracked) {
          std::string u;
          for (unsigned r : ops) {
            if (r < N) clear_aliases(i, f.in[i][r], u);
          }
          for (const auto &d : deaths) u += "  " + esc_set(d.first, false) + "\n";
          if (borrowed != 0) u += "  (eval (call void &\"mrbbc_esc_bump\"))\n";
          site.unsafe = u;
          site.safe_var = oc.fresh();
          declare(site.safe_var);
          pre += "  " + esc_set(site.safe_var, false) + "\n";
        }
        if (!site.prod.empty()) {
          site.prod_var = oc.fresh();
          declare(site.prod_var);
          pre += "  " + esc_set(site.prod_var, false) + "\n";
        }
        (void)owned;
      } else if (f.bit[i] >= 0) {
        site.new_var = oc.fresh();
        declare(site.new_var);
        pre += "  " + esc_set(site.new_var, false) + "\n";
      }
      if (site.tracked || !site.prod.empty() || !site.new_var.empty()) plan.sites[in.pc] = site;
      const EscSite *s = plan.sites.count(in.pc) != 0 ? &plan.sites.at(in.pc) : nullptr;
      if (s != nullptr && s->tracked) {
        post += "  (if " + s->safe_var + " (then) (else\n" + s->unsafe + "  ))\n";
      }
      for (const auto &d : deaths) {
        post += "  (if " + d.first + " (then (eval (call void &\"mrbbc_obj_dead\" $\"" + d.second + "\" " + plan.e0 + "))))\n";
      }
      if (s != nullptr && !s->new_var.empty()) post += "  (set " + plan.own.at(cl.a) + " " + s->new_var + ")\n";
      if (s != nullptr && !s->prod_var.empty()) {
        const std::string t = oc.fresh(), tb = oc.fresh();
        post += "  (if " + s->prod_var + " (then (let " + t + " int (call int &\"mrbbc_esc_take\" " + oc.reg(cl.a) + "))\n";
        post += "    (let " + tb + " bool (ne int " + t + " (const int 0))) (set " + plan.own.at(cl.a) + " " + tb + ")))\n";
      }
    }
    // the writes: the flags of what an instruction may write are cleared before it (after the deaths saved theirs)
    for (unsigned r : esc_writes(in, N)) {
      const auto o = plan.own.find(r);
      if (o != plan.own.end() && !(in.op == mrb::OP_MOVE && x[0] == x[1])) pre += "  " + esc_set(o->second, false) + "\n";
    }
    // a MOVE of an owned value: the flag moves with it when the source is dead after it
    if (in.op == mrb::OP_MOVE && x[0] != x[1] && x[1] < N && plan.own.count(x[1]) != 0 &&
        (f.in[i][x[1]] & ~kEscBorrowed) != 0 && !out[x[1]] && plan.own.count(x[0]) != 0) {
      post += "  (set " + plan.own.at(x[0]) + " " + plan.own.at(x[1]) + ") " + esc_set(plan.own.at(x[1]), false) + "\n";
    }
    // a return: the owned values not returned die, and a producer reports whether it owns the one it returns
    const bool ret = in.op == mrb::OP_RETURN || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
                     in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE;
    if (ret) {
      const unsigned rr = in.op == mrb::OP_RETURN ? x[0] : 0;
      const std::uint64_t given = in.op == mrb::OP_RETURN ? f.in[i][rr] & ~kEscBorrowed : 0;
      for (const auto &o : plan.own) {
        if (in.op == mrb::OP_RETURN && (o.first == rr || (f.in[i][o.first] & given) != 0)) continue;
        if ((f.in[i][o.first] & ~kEscBorrowed) == 0) continue;
        pre += "  (if " + o.second + " (then (eval (call void &\"mrbbc_obj_dead\" " + oc.reg(o.first) + " " + plan.e0 + "))))\n";
      }
      if (producer) {
        const std::string call = "(eval (call void &\"mrbbc_esc_ret\" " + oc.reg(rr) + " (const long ";
        if (given != 0 && plan.own.count(rr) != 0) {
          pre += "  (if " + plan.own.at(rr) + " (then " + call + "1) " + plan.e0 + "))) (else " + call + "0) " + plan.e0 + "))))\n";
        } else {
          pre += "  " + call + "0) " + plan.e0 + "))\n";
        }
      }
    }
    if (!pre.empty()) plan.pre[i] = pre;
    if (!post.empty()) plan.post[i] = post;
    any = any || !pre.empty() || !post.empty();
  }
  if (!any) return EscPlan{};
  plan.prologue = decl;
  return plan;
}

// The hook of a guarded call site (lower_send's dispatch, a self send's), after the lookup gave the method number id: the
// site's safe bool says whether it is a method that keeps nothing it is passed, prod whether it hands back what it owns.
void esc_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n) {
  if (c.esc == nullptr) return;
  const auto it = c.esc->sites.find(c.pc);
  if (it == c.esc->sites.end() || !it->second.call.guarded || it->second.call.name != name || it->second.call.a != a ||
      it->second.call.n != n)
    return;
  const EscSite &s = it->second;
  auto test = [&](const std::vector<int> &ids, const std::string &var) {
    for (int m : ids) {
      const std::string h = c.fresh();
      c.line("(let " + h + " bool (eq int " + id + " (const int " + num(m) + ")))");
      c.line("(if " + h + " (then " + esc_set(var, true) + "))");
    }
  };
  if (s.tracked) test(s.safe, s.safe_var);
  if (!s.prod_var.empty()) test(s.prod, s.prod_var);
}

// The new of R[a] with n arguments (no keywords, no splat) when the program has a simple initializer of that arity: the
// runtime makes (or reuses) the instance and sets its instance variables when the class's initialize is one of them, and
// the code goes on in an else branch that the caller closes otherwise. A site of the body's plan records that the instance
// is the body's.
bool esc_new_fast(Ctx &c, unsigned a, unsigned n, unsigned k) {
  Shared &sh = c.sh;
  if (k != 0 || n >= 15 || !esc_has_sinit(sh, n)) return false;
  sh.sinit_used = true;
  const std::string cell = "mrbbc_sinitc" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << cell << "\" (array 128 char) 128 8 (static) (init (zero 0 128)))\n";
  const std::string ok = c.fresh(), okb = c.fresh();
  const std::string rec = stk_new_rec(c, a, n);  // (objects kept on the stack)
  c.line("(let " + ok + " int (call int &\"" + (rec.empty() ? "mrbbc_new_simple" : "mrbbc_new_stack") + "\" " + c.reg(a) + " " +
         c.reg(a) + " " + c.reg(n != 0 ? a + 1 : a) + " (const long " + num(n) + ") @\"" + cell + "\" @\"mrbbc_sinits\"" +
         (rec.empty() ? "" : " " + rec) + "))");
  c.line("(let " + okb + " bool (ne int " + ok + " (const int 0)))");
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.call.fresh && it->second.call.a == a && it->second.call.n == n &&
        !it->second.new_var.empty())
      c.line("(set " + it->second.new_var + " " + okb + ")");
  }
  c.line("(if " + okb + " (then) (else");
  return true;
}

// Objects kept on the stack (docs/notes/mrbbc-pathb.md, "Objects kept on the stack"; MMC's stack allocation, plan item 3 of
// mrbbc-miura-survey.md). A new site of a simple initializer (esc_new_fast) whose instance the body passes to calls that
// the lookup decides at run time makes the instance in a slot of its C frame (mrbbc_new_stack), not on the heap: a
// collector header that no sweep sees (it is on no list), the object and its inline ivar slots. Two kinds of methods may
// be given it:
//   - an accessor of the program (attr_reader, attr_writer, attr_accessor) whose receiver it is;
//   - a body of the program that lets the parameter at that position out nowhere (stk_sealed_of): the body only moves it,
//     tests it, reads and writes its own instance variables when it is self, and calls methods of names some accessor has
//     with it as the receiver. At those calls the body checks the number the lookup found itself: any other method gets
//     the object escaped (mrbbc_stk_escape) first.
// The site's owner checks the number the lookup found at every call it passes the object to (stk_send_hook): any other
// method (a redefinition, method_missing, send, a builtin, a native method) gets the object escaped first. Every other use
// that may keep it (a store, a return, an operator, an index, an array literal, the arguments of a new, a call the lowering
// takes another path for) escapes it first too. Escaping copies the object to the heap once, records the copy in the slot
// (its forward), replaces every register of the frame that may hold it, and counts a move; an owner that called a body
// compares the count after the call and replaces its registers that may hold a moved object (mrbbc_stk_fix). A site is one
// only when no register live after it may hold the instance it made the time before (the slot is made again), and the
// program names nothing that can see a frame's registers or every object (eval, binding, ObjectSpace).

constexpr std::size_t kObjRecBytes = 512;  // a stack object's slot (the runtime's MRBBC_OBJ_REC_BYTES)

// The operands of a guarded call by position: self (R0 for a self send), then the arguments.
std::vector<unsigned> stk_operands(const EscCall &cl) {
  std::vector<unsigned> ops;
  ops.push_back(cl.self ? 0u : cl.a);
  for (unsigned k = 1; k <= cl.n; ++k) ops.push_back(cl.a + k);
  return ops;
}

// The registers a use may let a stack object out of (esc_leaks's), but for ADDILV and SUBILV only the operand: the working
// space after it is written before the runtime's path reads it.
std::vector<unsigned> stk_leaks(const mrb::Insn &in, const EscCall &cl) {
  if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) return {in.args.at(0)};
  return esc_leaks(in, cl);
}

std::uint64_t stk_deep_bad(const Shared &sh, const EscFlow &f, std::size_t i, std::uint64_t params);

// The parameter positions of a body (0 is self) that a stack object may be passed at: no use lets the value out (a store,
// an operator, an index, a return, an argument of any call), and every call it is passed to has it as the receiver and a
// name some accessor of the program has (the body escapes it there for any other method).
std::set<unsigned> stk_sealed_of(const Shared &sh, const mrb::Irep &body) {
  std::set<unsigned> out;
  const auto e = sh.esc.find(&body);
  if (e == sh.esc.end() || !e->second.ok || sh.pruned.count(&body) != 0) return out;
  const std::uint64_t params = esc_param_bits(body);
  const EscFlow f = esc_flow(sh, body, params);
  if (!f.ok) return out;
  std::uint64_t bad = 0;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const mrb::Insn &in = f.insns[i];
    const EscCall &cl = f.call[i];
    for (unsigned r : stk_leaks(in, cl)) {
      if (r < f.N) bad |= f.in[i][r];
    }
    if (in.op == mrb::OP_RETURN) bad |= f.in[i][in.args[0]];
    if (in.op == mrb::OP_RETSELF) bad |= f.in[i][0];
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) {
      for (unsigned r = 0; r < f.N; ++r) bad |= f.in[i][r];  // (it may do a later call's work: ary_fuse)
    }
    if (cl.guarded) bad |= stk_deep_bad(sh, f, i, params);  // (calls that pass them on: stk_deep_bad)
  }
  for (unsigned p = 0; p < 16; ++p) {
    if (((params & ~bad) >> p) & 1) out.insert(p);
  }
  return out;
}

// The methods of a guarded call of name that keep a stack object passed at the positions P, by number: the accessors when
// P is the receiver alone, and (with bodies) the bodies whose sealed positions hold P, which callees collects.
void stk_safe(const Shared &sh, const std::string &name, const std::set<unsigned> &P, bool bodies, std::vector<int> &out,
              std::set<const mrb::Irep *> *callees) {
  const auto named = sh.methods_named.find(name);
  if (named == sh.methods_named.end()) return;
  for (int m : named->second) {
    if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || m == sh.dm_id || m == sh.dyn_reader ||
        m == sh.dyn_writer || std::find(out.begin(), out.end(), m) != out.end())
      continue;
    if (sh.methods[m] == nullptr) {
      if (sh.accessors.count(m) != 0 && P.size() == 1 && *P.begin() == 0) out.push_back(m);
      continue;
    }
    if (!bodies || sh.pruned.count(sh.methods[m]) != 0) continue;
    const auto s = sh.stk_sealed.find(sh.methods[m]);
    if (s == sh.stk_sealed.end()) continue;
    bool all = true;
    for (unsigned p : P) all = all && s->second.count(p) != 0;
    if (!all) continue;
    out.push_back(m);
    if (callees != nullptr) callees->insert(sh.methods[m]);
  }
}

// Objects a callee makes in its caller's slot (docs/notes/mrbbc-pathb.md, "Objects a callee makes in its caller's slot";
// MMC's objects bump-allocated in the frame of the caller one level up). `def add(o) = Vec.new(@x + o.x, @y + o.y)`
// returns an instance it made; its caller's site (a guarded call whose method is a producer) is one of the stack sites
// when the caller passes the result only to methods that keep nothing of it (stk_prepare's tests, as for a new). The
// branch that calls such a method then asks for its slot (mrbbc_sret_ask, sret_ask), the method's function takes the
// request on entry (mrbbc_sret_take, root_frame), and its last new fills the slot (mrbbc_new_stack, stk_new_rec) instead of
// a heap object; any other method, or a body the caller did not ask, makes a heap object as before. The new must be the
// body's last act (only MOVEs of its value and the RETURN follow it), so nothing of the callee reads its parameters after
// the slot was filled again, even when the receiver was the slot's previous object (`acc = acc.add(d)`).

// The news of a body that are its last act: a new of a simple initializer's arity (esc_flow's source) followed only by
// MOVEs of its value and the RETURN of it.
std::set<std::size_t> sret_body_news(Shared &sh, const mrb::Irep &body) {
  std::set<std::size_t> out;
  const auto e = sh.esc.find(&body);
  if (e == sh.esc.end() || !e->second.ok || sh.pruned.count(&body) != 0 || sh.dm_bodies.count(&body) != 0 ||
      !body.reps.empty())
    return out;
  const EscFlow f = esc_flow(sh, body, esc_param_bits(body));
  if (!f.ok) return out;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const EscCall &cl = f.call[i];
    if (!cl.fresh || cl.self || f.bit[i] < 0) continue;
    unsigned r = cl.a;
    std::size_t j = i + 1;
    for (; j < f.insns.size() && f.insns[j].op == mrb::OP_MOVE && f.insns[j].args.at(1) == r; ++j) r = f.insns[j].args.at(0);
    if (j < f.insns.size() && f.insns[j].op == mrb::OP_RETURN && f.insns[j].args.at(0) == r) out.insert(f.insns[i].pc);
  }
  return out;
}

void sret_prepare(Shared &sh, const std::set<const mrb::Irep *> &bodies) {
  for (const mrb::Irep *b : bodies) {
    std::set<std::size_t> n = sret_body_news(sh, *b);
    if (!n.empty()) sh.sret_news[b] = std::move(n);
  }
}

// Whether the method numbered m is a body whose last new may fill its caller's slot.
bool sret_target(const Shared &sh, int m) {
  return m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && m != sh.dm_id &&
         sh.accessors.count(m) == 0 && sh.pruned.count(sh.methods[m]) == 0 && sh.sret_news.count(sh.methods[m]) != 0;
}

// Whether a guarded call may be given an instance made in its slot: some method of its name is such a body.
bool sret_site(const Shared &sh, const EscCall &cl) {
  if (!cl.guarded) return false;
  const auto named = sh.methods_named.find(cl.name);
  if (named == sh.methods_named.end()) return false;
  for (int m : named->second) {
    if (sret_target(sh, m)) return true;
  }
  return false;
}

// Sealed callees more than one level deep (docs/notes/mrbbc-pathb.md, "Sealed bodies that pass their parameters on"). A
// sealed body may pass a parameter on to a guarded call, at any position, when some method of the call's name keeps it:
// an accessor when it is only the receiver, or a body sealed at every position the call passes one at (the greatest
// fixpoint: every body starts sealed at all its parameters). As at a site, the call checks the number the lookup found
// (stk_send_hook) and escapes the parameters for any other method, and after a call of a body it compares the count of
// moves and replaces its registers that may hold one that moved (mrbbc_stk_fix); its own caller then does the same, so
// each level fixes its own registers.

// The parameters (bits of params) that the guarded call at i may let out: those it passes when no method of its name keeps
// them all.
std::uint64_t stk_deep_bad(const Shared &sh, const EscFlow &f, std::size_t i, std::uint64_t params) {
  const std::vector<unsigned> ops = stk_operands(f.call[i]);
  std::set<unsigned> P;
  std::uint64_t bits = 0;
  for (unsigned p = 0; p < ops.size(); ++p) {
    if (ops[p] < f.N && (f.in[i][ops[p]] & params) != 0) {
      P.insert(p);
      bits |= f.in[i][ops[p]];
    }
  }
  if (P.empty()) return 0;
  std::vector<int> safe;
  stk_safe(sh, f.call[i].name, P, true, safe, nullptr);
  return safe.empty() ? bits : 0;
}

void stk_deep_sealed(Shared &sh, const std::set<const mrb::Irep *> &bodies) {
  for (const mrb::Irep *b : bodies) {
    const auto e = sh.esc.find(b);
    if (e == sh.esc.end() || !e->second.ok) continue;
    const std::uint64_t params = esc_param_bits(*b);
    for (unsigned p = 0; p < 16; ++p) {
      if ((params >> p) & 1) sh.stk_sealed[b].insert(p);
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (const mrb::Irep *b : bodies) {
      const auto it = sh.stk_sealed.find(b);
      if (it == sh.stk_sealed.end()) continue;
      std::set<unsigned> s = stk_sealed_of(sh, *b);
      if (s != it->second) {
        it->second = std::move(s);
        changed = true;
      }
    }
  }
  for (auto it = sh.stk_sealed.begin(); it != sh.stk_sealed.end();) {
    if (it->second.empty()) it = sh.stk_sealed.erase(it);
    else ++it;
  }
}

// The callees' own callees: the bodies a callee may pass its sealed parameters to, to a fixpoint.
void stk_deep_callees(Shared &sh) {
  std::vector<const mrb::Irep *> work(sh.stk_callees.begin(), sh.stk_callees.end());
  while (!work.empty()) {
    const mrb::Irep *b = work.back();
    work.pop_back();
    const auto sl = sh.stk_sealed.find(b);
    if (sl == sh.stk_sealed.end()) continue;
    std::uint64_t cb = 0;
    for (unsigned p : sl->second) cb |= std::uint64_t{1} << p;
    const EscFlow f = esc_flow(sh, *b, esc_param_bits(*b));
    if (!f.ok) continue;
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      if (!f.call[i].guarded) continue;
      const std::vector<unsigned> ops = stk_operands(f.call[i]);
      std::set<unsigned> P;
      for (unsigned p = 0; p < ops.size(); ++p) {
        if (ops[p] < f.N && (f.in[i][ops[p]] & cb) != 0) P.insert(p);
      }
      if (P.empty()) continue;
      std::vector<int> safe;
      std::set<const mrb::Irep *> callees;
      stk_safe(sh, f.call[i].name, P, true, safe, &callees);
      for (const mrb::Irep *k : callees) {
        if (sh.stk_callees.insert(k).second) work.push_back(k);
      }
    }
  }
}

// Before the lowering: the sealed positions of every body, then the new sites of each body that keep their instance on the
// stack (some call it is passed to has a method that keeps it, and no register live after the site may hold the instance
// made before), and the bodies those calls may pass it to.
void stk_prepare(Shared &sh, const mrb::Irep &root) {
  if (g_module_mode || (g_value_bytes == 4 && g_pointer_bytes == 8)) return;  // (a 4-byte value holds no stack address)
  static const std::set<std::string> sees = {"binding", "local_variables", "local_variable_get", "local_variable_set", "eval",
                                             "instance_eval", "instance_exec", "class_eval", "class_exec", "module_eval",
                                             "module_exec", "ObjectSpace", "each_object", "count_objects", "_id2ref"};
  bool blind = false;
  std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &r) {
    for (const std::string &s : r.syms) blind = blind || sees.count(s) != 0;
    for (const mrb::Irep &k : r.reps) scan(k);
  };
  scan(root);
  if (blind) return;
  std::set<const mrb::Irep *> bodies;
  for (const mrb::Irep *b : sh.methods) {
    if (b != nullptr && sh.pruned.count(b) == 0) bodies.insert(b);
  }
  sret_prepare(sh, bodies);
  stk_deep_sealed(sh, bodies);  // (the sealed positions, to a fixpoint over the calls that pass parameters on)
  for (const mrb::Irep *b : bodies) {
    const auto e = sh.esc.find(b);
    if (e == sh.esc.end() || !e->second.ok) continue;
    const EscFlow f = esc_flow(sh, *b, esc_param_bits(*b));
    if (!f.ok) continue;
    std::vector<std::pair<std::size_t, std::size_t>> loops;  // the instructions from a back edge's target to its source
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      for (std::size_t k : f.succ[i]) {
        if (k <= i) loops.emplace_back(k, i);
      }
    }
    for (std::size_t i = 0; i < f.insns.size(); ++i) {
      const bool sret = sret_site(sh, f.call[i]);  // (a call whose method may make its instance in the slot)
      if ((!f.call[i].fresh && !sret) || f.bit[i] < 0) continue;
      const std::uint64_t bit = std::uint64_t{1} << f.bit[i];
      const std::vector<bool> out = f.live_out(i);
      bool again = false;
      for (unsigned q = 0; q < f.N; ++q) again = again || (q != f.call[i].a && out[q] && (f.in[i][q] & bit) != 0);
      if (again) continue;
      bool kept = false, colder = false;
      std::set<const mrb::Irep *> callees;
      for (std::size_t j = 0; j < f.insns.size(); ++j) {
        if (!f.call[j].guarded) continue;
        const std::vector<unsigned> ops = stk_operands(f.call[j]);
        std::set<unsigned> P;
        for (unsigned p = 0; p < ops.size(); ++p) {
          if (ops[p] < f.N && (f.in[j][ops[p]] & bit) != 0) P.insert(p);
        }
        if (P.empty()) continue;
        // (a call in a loop the site is not in runs the checks more often than the site saves an allocation)
        for (const auto &l : loops) colder = colder || (l.first <= j && j <= l.second && (i < l.first || i > l.second));
        std::vector<int> safe;
        stk_safe(sh, f.call[j].name, P, true, safe, &callees);
        kept = kept || !safe.empty();
      }
      if (!kept || colder) continue;
      (sret ? sh.stk_srets : sh.stk_news)[b].insert(f.insns[i].pc);
      sh.stk_callees.insert(callees.begin(), callees.end());
    }
  }
  stk_deep_callees(sh);  // (the bodies the callees pass them on to)
}

// A call site of a body's plan: the methods that keep what it passes, the registers escaped for any other method and the
// positions of the argument vector copied again then, and the registers fixed after it when a body may have moved an object.
struct StkSite {
  std::string name;
  unsigned a = 0, n = 0;
  bool self = false, taken = false;
  std::vector<int> safe;
  std::vector<unsigned> escape, pos, fix;
  std::string before;  // the count of moves before the call
};

// A body's plan: the registers escaped before each instruction that may keep them, the call sites, and the new sites.
struct StkPlan {
  std::string prologue, ctr;
  std::map<std::size_t, std::vector<unsigned>> pre;  // by instruction index
  std::map<std::size_t, StkSite> sites;              // by pc
  std::set<std::size_t> news;                         // by pc
  std::map<std::size_t, std::string> srets;           // the calls whose method may make its instance in the slot, by pc
};

// The plan of a method body (empty when it has no new site and is no callee). The stack objects are the instances of its
// new sites (sb) and, in a callee, its sealed parameters (cb: any of them may be one, and they may be the same object).
StkPlan stk_plan(Shared &sh, const mrb::Irep &irep, Ctx &oc) {
  StkPlan plan;
  const auto nw = sh.stk_news.find(&irep);
  const bool callee = sh.stk_callees.count(&irep) != 0;
  const auto sr = sh.stk_srets.find(&irep);
  if (nw == sh.stk_news.end() && !callee && sr == sh.stk_srets.end()) return plan;
  if (oc.heap || oc.kind != Kind::Method) throw std::runtime_error("internal: a body of objects kept on the stack has no plan");
  const EscFlow f = esc_flow(sh, irep, esc_param_bits(irep));
  if (!f.ok) throw std::runtime_error("internal: a body of objects kept on the stack is not analyzed");
  std::uint64_t sb = 0, cb = 0;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    if (nw != sh.stk_news.end() && f.call[i].fresh && f.bit[i] >= 0 && nw->second.count(f.insns[i].pc) != 0) {
      sb |= std::uint64_t{1} << f.bit[i];
      plan.news.insert(f.insns[i].pc);
    }
    if (sr != sh.stk_srets.end() && f.call[i].guarded && f.bit[i] >= 0 && sr->second.count(f.insns[i].pc) != 0) {
      sb |= std::uint64_t{1} << f.bit[i];
      plan.srets[f.insns[i].pc] = f.call[i].name;
    }
  }
  if (callee) {
    for (unsigned p : sh.stk_sealed[&irep]) cb |= std::uint64_t{1} << p;
  }
  const std::uint64_t t = sb | cb;
  auto holding = [&](std::size_t i, std::uint64_t bits) {
    std::vector<unsigned> v;
    for (unsigned r = 0; r < f.N; ++r) {
      if ((f.in[i][r] & bits) != 0) v.push_back(r);
    }
    return v;
  };
  std::string decl;
  for (std::size_t i = 0; i < f.insns.size(); ++i) {
    const mrb::Insn &in = f.insns[i];
    const EscCall &cl = f.call[i];
    std::uint64_t kept = 0;
    for (unsigned r : stk_leaks(in, cl)) {
      if (r < f.N) kept |= f.in[i][r] & t;
    }
    if (in.op == mrb::OP_RETURN) kept |= f.in[i][in.args[0]] & t;
    if (in.op == mrb::OP_RETSELF) kept |= f.in[i][0] & t;
    if (in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2) kept |= t;  // (it may do a later call's work: ary_fuse)
    if ((kept & cb) != 0) kept |= cb;
    if (kept != 0) {
      std::vector<unsigned> v = holding(i, kept);
      if (!v.empty()) plan.pre[i] = std::move(v);
    }
    if (!cl.guarded) continue;
    const std::vector<unsigned> ops = stk_operands(cl);
    std::set<unsigned> P;
    std::uint64_t bits = 0;
    for (unsigned p = 0; p < ops.size(); ++p) {
      if (ops[p] < f.N && (f.in[i][ops[p]] & t) != 0) {
        P.insert(p);
        bits |= f.in[i][ops[p]] & t;
      }
    }
    if (P.empty()) continue;
    if ((bits & cb) != 0) bits |= cb;
    StkSite s;
    s.name = cl.name;
    s.a = cl.a;
    s.n = cl.n;
    s.self = cl.self;
    stk_safe(sh, cl.name, P, true, s.safe, nullptr);  // (a callee passes its parameters on to sealed bodies: stk_deep_bad)
    s.escape = holding(i, bits);
    s.pos.assign(P.begin(), P.end());
    for (int m : s.safe) {
      if (sh.methods[m] != nullptr && s.before.empty()) {
        s.fix = holding(i, sb | cb);  // (a callee's own callee may move its parameters too)
        s.before = oc.fresh();
        decl += "  (let " + s.before + " long (const long 0))\n";
      }
    }
    plan.sites[in.pc] = std::move(s);
  }
  if (!decl.empty()) {
    plan.ctr = oc.fresh();
    decl = "  (let " + plan.ctr + " (ptr long) (call (ptr long) &\"mrbbc_stk_counter\"))\n" + decl;
  }
  plan.prologue = decl;
  return plan;
}

std::string stk_escapes(Ctx &c, const std::vector<unsigned> &regs) {
  std::string out;
  for (unsigned r : regs) out += "  (eval (call void &\"mrbbc_stk_escape\" " + c.reg(r) + "))\n";
  return out;
}

// Before instruction idx: the registers it may let a stack object out of are escaped.
void stk_pre(Ctx &c, std::size_t idx) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->pre.find(idx);
  if (it != c.stk->pre.end()) c.body << stk_escapes(c, it->second);
}

// The hook of a guarded call site (lower_send's dispatch, a self send's), after the lookup gave the method number id: a
// method of the site's safe ones keeps the stack objects it is passed, any other gets them escaped (and the argument vector
// argv the copies).
void stk_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, const std::string &argv) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->sites.find(c.pc);
  if (it == c.stk->sites.end() || it->second.name != name || it->second.a != a || it->second.n != n) return;
  StkSite &s = it->second;
  s.taken = true;
  if (!s.before.empty()) {
    const std::string t = c.fresh();
    c.line("(let " + t + " long (load long " + c.stk->ctr + "))");
    c.line("(set " + s.before + " " + t + ")");
  }
  const std::string skip = "\"stks" + c.fresh().substr(1) + "\"";
  for (int m : s.safe) {
    const std::string h = c.fresh();
    c.line("(let " + h + " bool (eq int " + id + " (const int " + num(m) + ")))");
    c.line("(if " + h + " (then (goto " + skip + ")))");
  }
  c.body << stk_escapes(c, s.escape);
  for (unsigned p : s.pos) {
    const unsigned r = p == 0 ? (s.self ? 0u : s.a) : s.a + p;
    const std::string q = c.fresh();
    c.line("(let " + q + " (ptr unsigned_char) (offset " + argv + " " + num(kV() * p) + "))");
    c.line("(copy " + vsize() + " " + q + " " + c.reg(r) + ")");
  }
  c.line("(label " + skip + ")");
}

// After the instruction at pc: a site whose call another path lowered (a builtin of the name, send, the shared
// dispatcher's find_and_call, ...) escapes its objects at the start of the instruction's code (mark); a site that called a
// body replaces the registers that may hold an object the body moved.
void stk_post(Ctx &c, std::size_t pc, std::streamoff mark) {
  if (c.stk == nullptr) return;
  const auto it = c.stk->sites.find(pc);
  if (it == c.stk->sites.end()) return;
  const StkSite &s = it->second;
  if (!s.taken) {
    std::string b = c.body.str();
    b.insert(static_cast<std::size_t>(mark), stk_escapes(c, s.escape));
    c.body.str("");
    c.body << b;
    return;
  }
  if (s.before.empty() || s.fix.empty()) return;
  const std::string t = c.fresh(), ch = c.fresh();
  c.line("(let " + t + " long (load long " + c.stk->ctr + "))");
  c.line("(let " + ch + " bool (ne long " + t + " " + s.before + "))");
  c.line("(if " + ch + " (then");
  for (unsigned r : s.fix) c.line("  (eval (call void &\"mrbbc_stk_fix\" " + c.reg(r) + "))");
  c.line("))");
}

// The new at the instruction being lowered: the slot its instance is made in when it is a site of the plan, else "".
std::string stk_new_rec(Ctx &c, unsigned a, unsigned n) {
  (void)a;
  (void)n;
  if (!c.sret.empty() && c.sret_pcs.count(c.pc) != 0) return c.sret;  // (the caller's slot, or NULL: sret_news)
  if (c.stk == nullptr || c.stk->news.count(c.pc) == 0) return "";
  const std::string rec = "stkobj" + std::to_string(c.pc);
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == rec; }) == c.raw_slots.end())
    c.raw_slots.emplace_back(rec, kObjRecBytes);
  return "$\"" + rec + "\"";
}

// A method whose last news may fill its caller's slot (sret_news), when some caller asks: the pointer its function takes the
// request in (root_frame), and the pcs of those news (stk_new_rec).
void sret_setup(Ctx &c, const mrb::Irep &irep) {
  const auto it = c.sh.sret_news.find(&irep);
  if (it == c.sh.sret_news.end() || c.sh.stk_srets.empty()) return;
  c.sret = c.fresh();
  c.sret_pcs = it->second;
}

// The request of a branch that calls method m at the call being lowered, when it is a site of the body's plan whose
// instance is made in its slot and m a body that may make it there: the slot, asked right before the call.
std::string sret_ask(Ctx &c, int m, const std::string &name) {
  if (c.stk == nullptr || !sret_target(c.sh, m) || c.sh.stk_srets.empty()) return "";
  const auto it = c.stk->srets.find(c.pc);
  if (it == c.stk->srets.end() || it->second != name) return "";
  const std::string rec = "stkobj" + std::to_string(c.pc);
  if (std::find_if(c.raw_slots.begin(), c.raw_slots.end(), [&](const auto &r) { return r.first == rec; }) == c.raw_slots.end())
    c.raw_slots.emplace_back(rec, kObjRecBytes);
  return "(eval (call void &\"mrbbc_sret_ask\" $\"" + rec + "\")) ";
}

// Blocks given to program methods that do not let them escape (docs/notes/mrbbc-pathb.md, "Blocks given to program
// methods"). `obj.each { |x| }` of a program's `def each; ...; yield x; ...; end` made a closure on the heap at each BLOCK,
// and each yield went through mrbbc_yield and the mrbbc_user_yield dispatcher. When the lookup finds a method whose body
// keeps no reference to its block (pblk_body), the closure is a record in the caller's C frame instead (mrbbc_block_rec),
// and the method runs as its second entry mrb_m<n>_y, which reads the record's frame and block number once and calls the
// block's function at each yield. Any other callee (a method defined later, another method of the name, method_missing, a
// builtin, a native method) gets the closure on the heap (mrbbc_blk_promote, before the branches or at the start of a call
// another path lowers), as before.
//
// The body: a method with no blocks of its own, no super or zsuper, and no name that can take or see its block another way
// (proc, lambda, binding, send, ...). Its block is read only by a BLKPUSH right before a BLKCALL of the same register (a
// yield), and, with &b, the registers that may hold the parameter (block_flow) are read only by a MOVE, a conditional jump
// or `b.call(args)` (a SEND of call on a register that must hold it, no splat or keywords, not passed as an argument).
const PblkBody &pblk_body(Shared &sh, const mrb::Irep &body) {
  PblkBody &pb = sh.pb.bodies[&body];
  if (pb.done) return pb;
  pb.done = true;
  if (!body.reps.empty() || sh.pruned.count(&body) != 0 || sh.dm_bodies.count(&body) != 0) return pb;
  Params pr;
  if (!body_params(body, pr)) return pb;
  static const std::set<std::string> sees_block = {
      "proc", "lambda", "Proc", "binding", "local_variables", "eval", "instance_eval", "instance_exec", "class_eval",
      "class_exec", "module_eval", "module_exec", "send", "__send__", "public_send", "method", "define_method",
      "define_singleton_method", "to_proc"};
  for (const std::string &s : body.syms) {
    if (sees_block.count(s) != 0) return pb;
  }
  if (pr.blk && sh.defined.count("call") != 0) return pb;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  const BlockFlow flow = block_flow(body, pr);
  std::set<std::size_t> yields, calls;
  for (std::size_t i = 1; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    const std::vector<std::uint32_t> &x = in.args;
    if (in.op == mrb::OP_SUPER || in.op == mrb::OP_ARGARY) return pb;
    if (in.op == mrb::OP_BLKPUSH) {
      if (in.ext != 0 || (x[1] & 0xf) != 0 || i + 1 >= insns.size() || insns[i + 1].op != mrb::OP_BLKCALL ||
          insns[i + 1].ext != 0 || insns[i + 1].args[0] != x[0])
        return pb;
      continue;
    }
    const BlockRegisters &st = block_registers(flow, in.pc);
    auto holder = [&](unsigned r) { return st.may.count(r) != 0; };
    if (in.op == mrb::OP_BLKCALL) {
      if (insns[i - 1].op != mrb::OP_BLKPUSH || insns[i - 1].args[0] != x[0]) return pb;
      for (unsigned r = x[0] + 1; r <= x[0] + x[1]; ++r) {
        if (holder(r)) return pb;
      }
      yields.insert(in.pc);
      continue;
    }
    if (st.may.empty()) continue;
    if (in.op == mrb::OP_MOVE || in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) continue;
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && in.ext == 0 && sym_at(body, x[1], in.pc) == "call" &&
        st.must.count(x[0]) != 0) {
      const unsigned n = in.op == mrb::OP_SEND ? (x[2] & 0x0f) : 0, k = in.op == mrb::OP_SEND ? (x[2] >> 4) : 0;
      if (k != 0 || n == 15) return pb;
      for (unsigned r = x[0] + 1; r <= x[0] + n + 1; ++r) {
        if (holder(r)) return pb;
      }
      calls.insert(in.pc);
      continue;
    }
    if (in.op == mrb::OP_SENDB && in.ext == 0) {
      // h.each(&b): the block register must hold the parameter, and nothing else of the call may
      const unsigned n = x[2] & 0x0f, k = x[2] >> 4;
      const std::string &name = sym_at(body, x[1], in.pc);
      int kind = -1;
      if (n == 0 && name == "each") kind = kItEach;
      else if (n == 0 && (name == "map" || name == "collect")) kind = kItMap;
      else if (n == 0 && name == "times") kind = kItTimes;
      else if (n == 1 && name == "upto") kind = kItUpto;
      else if (n == 1 && name == "downto") kind = kItDownto;
      if (kind >= 0 && k == 0 && st.must.count(block_reg(x[0], n, k)) != 0) {
        for (unsigned r = x[0]; r <= x[0] + n; ++r) {
          if (holder(r)) return pb;
        }
        pb.fwds[in.pc] = kind;
        continue;
      }
    }
    const RegUse u = reg_use(in);
    if (u.all) return pb;
    for (unsigned r : u.use) {
      if (holder(r)) return pb;
    }
  }
  pb.ok = true;
  pb.yields = std::move(yields);
  pb.calls = std::move(calls);
  return pb;
}

// The sites of a caller (a method or the main program, with no catch table): a SENDB or SSENDB of n < 15 positional
// arguments and no keywords, right after the BLOCK that writes its block register (a temporary), that no jump lands on,
// whose block the second entry can call as mrbbc_yield would (iter_block_ok: depth 1, no closure of its own, no &b), and
// whose name has a method that pblk_body accepts. Each such method's second entry calls the site's block directly.
void pblk_sites(Shared &sh, const mrb::Irep &irep) {
  if (!irep.catches.empty()) return;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  const std::set<std::size_t> landing = landing_pcs(irep, insns);
  std::map<std::size_t, PblkSite> out;
  for (std::size_t j = 1; j < insns.size(); ++j) {
    const mrb::Insn &in = insns[j], &prev = insns[j - 1];
    if ((in.op != mrb::OP_SENDB && in.op != mrb::OP_SSENDB) || prev.op != mrb::OP_BLOCK || in.ext != 0 || prev.ext != 0)
      continue;
    const unsigned a = in.args[0], n = in.args[2] & 0x0f, k = in.args[2] >> 4;
    if (k != 0 || n == 15 || prev.args[0] != block_reg(a, n, 0) || prev.args[0] < irep.nlocals) continue;
    if (landing.count(in.pc) != 0) continue;
    const std::string &name = sym_at(irep, in.args[1], in.pc);
    const auto named = sh.methods_named.find(name);
    if (named == sh.methods_named.end()) continue;
    const mrb::Irep &body = child_at(irep, prev.args[1], prev.pc);
    if (!iter_block_ok(sh, body)) continue;
    PblkSite s;
    for (int m : named->second) {
      if (m < 0 || static_cast<std::size_t>(m) >= sh.methods.size() || sh.methods[m] == nullptr || m == sh.dm_id ||
          m == sh.dyn_reader || m == sh.dyn_writer)
        continue;
      if (pblk_body(sh, *sh.methods[m]).ok) s.ids.insert(m);
    }
    if (s.ids.empty()) continue;
    s.block_pc = prev.pc;
    s.call_pc = in.pc;
    s.reg = prev.args[0];
    s.bid = number_of(sh.block_ids, body, "block");
    s.name = name;
    for (int m : s.ids) sh.pb.blocks[m].insert(s.bid);
    out[in.pc] = std::move(s);
  }
  if (!out.empty()) sh.pb.sites[&irep] = std::move(out);
}

// Before the lowering: the sites of the main program and of every method body. A record's address must be a value, which a
// 4-byte value of a 64-bit target cannot hold (its objects are in an arena below 2 GB), so that layout has none.
void pblk_prepare(Shared &sh, const mrb::Irep &root) {
  if (g_value_bytes == 4 && g_pointer_bytes == 8) return;
  pblk_sites(sh, root);
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    if (sh.methods[m] != nullptr && sh.pruned.count(sh.methods[m]) == 0 && static_cast<int>(m) != sh.dm_id)
      pblk_sites(sh, *sh.methods[m]);
  }
}

// The instruction at pc of the function being lowered: its site, which the call's emit_method_branches takes.
void pblk_enter(Ctx &c, std::size_t pc) {
  c.pb_site = nullptr;
  c.pb_taken = false;
  if (c.sh.pb.entry >= 0 && c.sh.methods[c.sh.pb.entry] == &c.irep) {
    const auto f = c.sh.pb.fwd_sites.find(&c.irep);
    if (f == c.sh.pb.fwd_sites.end()) return;
    const auto s = f->second.find(pc);
    if (s != f->second.end()) c.pb_site = &s->second;
    return;
  }
  const auto it = c.sh.pb.sites.find(&c.irep);
  if (it == c.sh.pb.sites.end()) return;
  const auto s = it->second.find(pc);
  if (s != it->second.end()) c.pb_site = &s->second;
}

// The BLOCK of a site: the closure is a record of this frame (a slot that is no root), in the block register.
bool pblk_block(Ctx &c, std::size_t pc, unsigned dst) {
  const auto it = c.sh.pb.sites.find(&c.irep);
  if (it == c.sh.pb.sites.end()) return false;
  for (const auto &e : it->second) {
    const PblkSite &s = e.second;
    if (s.block_pc != pc || s.reg != dst) continue;
    const std::string rec = "pbrec" + std::to_string(pc);
    c.raw_slots.emplace_back(rec, kBlkRecBytes);
    c.line("(eval (call void &\"mrbbc_block_rec\" " + c.reg(dst) + " $\"" + rec + "\" (const long " + num(s.bid) + ") " +
           c.reg(0) + " $\"frame\" $\"frame\"))");
    return true;
  }
  return false;
}

const PblkSite *pblk_take(Ctx &c, const std::string &name) {
  if (c.pb_site == nullptr || c.pb_taken || c.pb_site->name != name) return nullptr;
  c.pb_taken = true;
  return c.pb_site;
}

// Before the branches of a site's call: the record stays for the methods of s.ids (asked: their branches call the second
// entry), and moves to the heap for any other id (none is asked when the shared dispatcher runs the call).
void pblk_prelude(Ctx &c, const PblkSite &s, const std::string &id, std::vector<int> ids, bool asked) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  asked = asked || !(g_shared_dispatch && ids.size() > 1);  // (the count emit_method_branches tests, without duplicates)
  const std::string skip = "\"pbs" + c.fresh().substr(1) + "\"";
  if (asked) {
    for (int m : ids) {
      if (s.ids.count(m) == 0) continue;
      const std::string h = c.fresh();
      c.line("(let " + h + " bool (eq int " + id + " (const int " + num(m) + ")))");
      c.line("(if " + h + " (then (goto " + skip + ")))");
    }
  }
  if (s.fwd) {
    const std::string ok = c.fresh(), h = c.fresh();
    c.line("(let " + ok + " int (call int &\"mrbbc_blk_fwd_safe\" " + id + " " + c.reg(s.recv) + " (const int " + num(s.kind) +
           ")))");
    c.line("(let " + h + " bool (ne int " + ok + " (const int 0)))");
    c.line("(if " + h + " (then (goto " + skip + ")))");
  }
  c.line("(eval (call void &\"mrbbc_blk_promote\" " + c.reg(s.reg) + "))");
  c.line("(label " + skip + ")");
}

// The branch of method m at a site: its second entry when m is one of the site's methods.
std::string pblk_call(const PblkSite *s, int m, const std::string &args, std::string call) {
  if (s == nullptr || s->fwd || s->ids.count(m) == 0) return call;
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "_y\" " + args + "))";
}

// After the instruction at mark: a site whose call another path lowered (a builtin of the name, send, the shared dispatcher's
// find_and_call, ...) moves its record to the heap at the start of the call's code.
void pblk_fallback(Ctx &c, std::streamoff mark) {
  if (c.pb_site != nullptr && !c.pb_taken) {
    const PblkSite &site = *c.pb_site;
    std::string s = c.body.str();
    const std::string blk = site.fwd ? std::string("%2") : c.reg(site.reg);
    std::string add = "  (eval (call void &\"mrbbc_blk_promote\" " + blk + "))\n";
    if (site.fwd && c.sh.defined.count(site.name) == 0 && c.sh.native_names.count(site.name) == 0) {
      // a name only the runtime defines (the closed world of lower_send's builtins): its iterator, which on a plain
      // receiver keeps no reference to the block
      const std::string ok = c.fresh(), h = c.fresh();
      add = "  (let " + ok + " int (call int &\"mrbbc_blk_fwd_safe\" (const int -1) " + c.reg(site.recv) + " (const int " +
            num(site.kind) + ")))\n  (let " + h + " bool (ne int " + ok + " (const int 0)))\n  (if " + h + " (then) (else" +
            add.substr(1, add.size() - 2) + "))\n";
    }
    s.insert(static_cast<std::size_t>(mark), add);
    c.body.str("");
    c.body << s;
  }
  c.pb_site = nullptr;
}

// The prologue of a second entry (mrb_m<n>_y): the record's frame (the caller's) and block number, read once.
void pblk_entry_prologue(Ctx &c, const mrb::Irep &irep, Kind kind) {
  Shared &sh = c.sh;
  if (kind != Kind::Method || sh.pb.entry < 0 || sh.methods[sh.pb.entry] != &irep) return;
  c.pb_frame = c.fresh();
  c.pb_id = c.fresh();
  c.line("(let " + c.pb_frame + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_blk_frame\" %2))");
  c.line("(let " + c.pb_id + " long (call long &\"mrbbc_blk_id\" %2))");
}

// A BLKPUSH of a second entry's block: the record its site passed, which is not nil.
bool pblk_push(Ctx &c, unsigned dst) {
  if (c.pb_frame.empty()) return false;
  c.line("(copy " + vsize() + " " + c.reg(dst) + " %2)");
  return true;
}

// A yield (BLKCALL) or `b.call(args)` of a second entry's block, R[a] = the block's value of R[a+1] .. R[a+n]: argv[0] is
// the block's self (the caller's R(0)), and the site's block function is called with the caller's frame as its frame and
// home, as mrbbc_yield calls it for such a block. A block number no site passes (none, unless the record was not one)
// takes the yield's usual path. Not in a protected region (its function has no record).
bool pblk_direct(Ctx &c, std::size_t pc, unsigned a, unsigned n, bool call) {
  Shared &sh = c.sh;
  if (c.pb_frame.empty() || sh.pb.entry < 0) return false;
  const PblkBody &pb = pblk_body(sh, c.irep);
  if ((call ? pb.calls : pb.yields).count(pc) == 0) return false;
  const std::string argv = "argv" + std::to_string(pc);
  c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
  for (unsigned i = 1; i <= n; ++i) {
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
    c.line("(copy " + vsize() + " " + p + " " + c.reg(a + i) + ")");
  }
  c.line("(copy " + vsize() + " $\"" + argv + "\" " + c.pb_frame + ")");
  const std::string done = done_label(c);
  for (int b : sh.pb.blocks[sh.pb.entry]) {
    const std::string h = c.fresh();
    c.line("(let " + h + " bool (eq long " + c.pb_id + " (const long " + num(b) + ")))");
    c.line("(if " + h + " (then (eval (call void &\"mrb_b" + num(b) + "\" " + c.reg(a) + " $\"" + argv + "\" (const long " +
           num(n) + ") " + c.pb_frame + " " + c.pb_frame + " " + c.pb_frame + ")) (goto " + done + ")))");
  }
  c.line("(eval (call void &\"" + std::string(call ? "mrbbc_call_block" : "mrbbc_yield") + "\" " + c.reg(a) + " " + c.reg(a) +
         " $\"" + argv + "\" (const long " + num(n) + ")))");
  c.line("(label " + done + ")");
  emit_unwind_check(c);
  return true;
}

// Floats across calls (lower_irep's fnew_site): R[a] = R[a].new(R[a+1] .. R[a+n]) tried as the simple new first, with the
// arguments in args that an operator left unboxed staged as doubles (mrbbc_flt_stage) for their instance variables to keep
// (mrbbc_new_simple_flt). When it applies, the code jumps to the returned label, past the call's lowering; otherwise those
// arguments are boxed into their registers and the call's own lowering follows.
std::string emit_fnew_fast(Ctx &c, unsigned a, unsigned n, const std::vector<std::pair<unsigned, Unboxed>> &args) {
  Shared &sh = c.sh;
  sh.sinit_used = true;
  const std::string cell = "mrbbc_sinitc" + std::to_string(sh.ivar_ics++);
  sh.data << "(global \"" << cell << "\" (array 128 char) 128 8 (static) (init (zero 0 128)))\n";
  const std::string mask = c.fresh(), ok = c.fresh(), okb = c.fresh(), done = "\"fnew" + c.fresh().substr(1) + "\"";
  c.line("(let " + mask + " long (const long 0))");
  for (const auto &f : args) {
    const unsigned i = f.first - a - 1;
    const std::string m2 = c.fresh();
    c.line("(if " + f.second.flag + " (then (eval (call void &\"mrbbc_flt_stage\" (const long " + num(i) + ") " + f.second.d +
           ")) (let " + m2 + " long (or long " + mask + " (const long " + num(1LL << i) + "))) (set " + mask + " " + m2 + ")))");
  }
  const std::string rec = stk_new_rec(c, a, n);  // (objects kept on the stack)
  c.line("(let " + ok + " int (call int &\"" + (rec.empty() ? "mrbbc_new_simple_flt" : "mrbbc_new_stack_flt") + "\" " +
         c.reg(a) + " " + c.reg(a) + " " + c.reg(a + 1) + " (const long " + num(n) + ") @\"" + cell +
         "\" @\"mrbbc_sinits\" " + mask + (rec.empty() ? "" : " " + rec) + "))");
  c.line("(let " + okb + " bool (ne int " + ok + " (const int 0)))");
  if (c.esc != nullptr) {
    const auto it = c.esc->sites.find(c.pc);
    if (it != c.esc->sites.end() && it->second.call.fresh && it->second.call.a == a && it->second.call.n == n &&
        !it->second.new_var.empty())
      c.line("(set " + it->second.new_var + " " + okb + ")");
  }
  c.line("(if " + okb + " (then (goto " + done + ")))");
  for (const auto &f : args) {
    c.line("(if " + f.second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(f.first) + " " + f.second.d + "))))");
  }
  return done;
}

// Methods specialized by argument types (docs/notes/mrbbc-pathb.md, "Methods specialized by argument types"). A call site
// whose arguments' kinds (TyK) the type facts prove calls, in the branch of a method the lookup found, an entry of that method
// lowered with those facts seeded for its parameters (mrb_m<n>_t<k>), so that its operators on them need no tag tests. The
// argument vector and every other part of the call are as for mrb_m<n>; only the facts differ, so the entry is right for any
// caller whose arguments have them, and the open world is the lookup's: any other id, send, the shared dispatcher, super and
// method_missing call mrb_m<n>.
constexpr std::size_t kSpecMaxInsns = 200;  // the largest body specialized (instructions), when it has a loop
constexpr std::size_t kSpecMaxFlat = 60;    // and when it has none
constexpr std::size_t kSpecMaxVariants = 4;  // the most entries of one method
constexpr std::size_t kSpecBudget = 4000;   // the most instructions of all the entries of a module

// Whether a build without mruby-complex (no Complex value; type_facts' no_complex).
bool spec_no_complex(const Shared &sh) {
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  return no_complex;
}

// The loops of irep: the [target, jump] pc ranges of its backward jumps.
const std::vector<std::pair<std::size_t, std::size_t>> &spec_loops(Shared &sh, const mrb::Irep &irep) {
  const auto it = sh.spec.loops.find(&irep);
  if (it != sh.spec.loops.end()) return it->second;
  std::vector<std::pair<std::size_t, std::size_t>> out;
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    std::size_t t = SIZE_MAX;
    if (in.op == mrb::OP_JMP) t = jump_target(in, s16(in.args.at(0)));
    if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) t = jump_target(in, s16(in.args.at(1)));
    if (t <= in.pc) out.emplace_back(t, in.pc);
  }
  return sh.spec.loops[&irep] = std::move(out);
}

// Whether a call of body at pc of the function being lowered is worth an entry: the call is in a loop of its function or
// in a block (which an iterator may call many times), or body has a loop or calls its own name (recursion).
bool spec_hot(Ctx &c, const mrb::Irep &body) {
  if (c.kind == Kind::Block || &c.irep == &body || !spec_loops(c.sh, body).empty()) return true;
  const auto name = c.sh.method_names.find(&body);
  for (const mrb::Insn &in : mrb::decode_iseq(body)) {
    if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && name != c.sh.method_names.end() &&
        in.args.at(1) < body.syms.size() && sym_at(body, in.args.at(1), in.pc) == name->second)
      return true;
  }
  for (const auto &l : spec_loops(c.sh, c.irep)) {
    if (l.first <= c.pc && c.pc <= l.second) return true;
  }
  return false;
}

// The number of required parameters of method m when it may have specialized entries, else -1: a program body (not an
// accessor, a define_method or run-time accessor body, a pruned one) of required parameters only (and maybe &b), with no
// catch table, of at most kSpecMaxInsns instructions with a loop or kSpecMaxFlat without.
long spec_body(Shared &sh, int m) {
  if (m < g_method_base || m >= method_end(sh) || m == sh.dm_id || m == sh.dyn_reader || m == sh.dyn_writer ||
      sh.accessors.count(m) != 0)
    return -1;
  const mrb::Irep *body = method_body(sh, m);
  if (body == nullptr || sh.pruned.count(body) != 0) return -1;
  const auto it = sh.spec.bodies.find(body);
  if (it != sh.spec.bodies.end()) return it->second;
  long r = -1;
  Params pr;
  const std::size_t size = mrb::decode_iseq(*body).size();
  if (body->catches.empty() && body_params(*body, pr) && pr.opt == 0 && pr.rest == 0 && pr.post == 0 && pr.kd == 0 &&
      !pr.kdict && !pr.noblock && pr.req > 0 && pr.req < 15 &&
      size <= (spec_loops(sh, *body).empty() ? kSpecMaxFlat : kSpecMaxInsns))
    r = pr.req;
  sh.spec.bodies[body] = r;
  return r;
}

// Whether the facts tys of the parameters prove something more at one of body's operators (an operand) or calls (an
// argument, for the entries of the methods it calls) than the body's own facts.
bool spec_useful(Shared &sh, const mrb::Irep &body, const std::vector<int> &tys) {
  std::map<std::uint32_t, int> seed;
  for (std::size_t i = 0; i < tys.size(); ++i) {
    if (tys[i] != kTyNone) seed[static_cast<std::uint32_t>(i + 1)] = tys[i];
  }
  if (seed.empty()) return false;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(body);
  const bool nc = spec_no_complex(sh);
  const TypeFacts plain = type_facts(body, insns, nc), with = type_facts(body, insns, nc, nullptr, &seed);
  auto kind = [](const std::map<std::uint32_t, int> &f, std::uint32_t r) {
    const auto it = f.find(r);
    return it == f.end() ? static_cast<int>(kTyNone) : it->second;
  };
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    std::vector<std::uint32_t> regs;
    if (in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV || comparison_op(in.op)) {
      regs = {in.args.at(0), in.args.at(0) + 1};
    } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
      regs = {in.args.at(0)};
    } else if ((in.op == mrb::OP_SEND || in.op == mrb::OP_SSEND) && (in.args.at(2) & 0x0f) < 15) {
      for (std::uint32_t r = 1; r <= (in.args.at(2) & 0x0f); ++r) regs.push_back(in.args.at(0) + r);
    }
    for (std::uint32_t r : regs) {
      if (kind(plain[i], r) != kind(with[i], r)) return true;
    }
  }
  return false;
}

// The call site being lowered (each instruction): a SEND or SSEND of 1 to 14 positional arguments and no keywords, some of
// whose arguments have facts, gives emit_method_branches its name and those facts (spec_call).
void spec_site(Ctx &c, const mrb::Insn &in, const std::map<std::uint32_t, int> &facts) {
  c.spec_name.clear();
  c.spec_tys.clear();
  if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND) return;
  const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
  if (n == 0 || n >= 15 || k != 0 || in.args.at(1) >= c.irep.syms.size()) return;
  bool any = false;
  for (unsigned i = 1; i <= n; ++i) {
    const auto it = facts.find(in.args.at(0) + i);
    c.spec_tys.push_back(it == facts.end() ? static_cast<int>(kTyNone) : it->second);
    any = any || c.spec_tys.back() != kTyNone;
  }
  if (any) c.spec_name = sym_at(c.irep, in.args.at(1), in.pc);
  else c.spec_tys.clear();
}

// The call of method m in its branch of the site being lowered (spec_site): an entry of m whose facts the arguments have
// (one of the same facts, made on first use while m has fewer than kSpecMaxVariants and the facts prove more in its body,
// else one whose facts are weaker: none, or an Integer for a small integer), or call. args are the call's IR arguments.
std::string spec_call(Ctx &c, int m, const std::string &name, const std::string &argc, const std::string &args,
                      std::string call) {
  Shared &sh = c.sh;
  if (c.spec_name != name || c.spec_tys.empty()) return call;
  const long req = spec_body(sh, m);
  if (req != static_cast<long>(c.spec_tys.size()) || argc != "(const long " + num(req) + ")") return call;
  const std::vector<int> t = c.spec_tys;
  std::vector<std::vector<int>> &vs = sh.spec.variants[m];
  int pick = -1;
  for (std::size_t k = 0; k < vs.size() && pick < 0; ++k) {
    if (vs[k] == t) pick = static_cast<int>(k);
  }
  const mrb::Irep &body = *method_body(sh, m);
  const std::size_t size = mrb::decode_iseq(body).size();
  if (pick < 0 && vs.size() < kSpecMaxVariants && sh.spec.insns + size <= kSpecBudget && spec_hot(c, body) &&
      spec_useful(sh, body, t)) {
    sh.spec.insns += size;
    vs.push_back(t);
    pick = static_cast<int>(vs.size() - 1);
    sh.spec.pending.emplace_back(m, pick);
  }
  std::size_t best = 0;
  int alt = -1;
  for (std::size_t k = 0; pick < 0 && k < vs.size(); ++k) {
    std::size_t facts = 0;
    bool covers = true;
    for (std::size_t i = 0; i < t.size(); ++i) {
      const int v = vs[k][i];
      covers = covers && (v == kTyNone || v == t[i] || (v == kTyInt && t[i] == kTySmall));
      facts += v != kTyNone ? 1 : 0;
    }
    if (covers && facts > best) {
      best = facts;
      alt = static_cast<int>(k);
    }
  }
  if (pick < 0) pick = alt;
  if (pick < 0) return call;
  return "(eval (call void &\"mrb_m" + std::to_string(m) + "_t" + std::to_string(pick) + "\" " + args + "))";
}

// The identity of unboxed Float locals (flt_local in lower_irep): a MOVE from one such local to another copies the double, and
// each would make its own box when a read needs a value, so `d = c; c.equal?(d)` was false. The partners of a local are the
// (up to two) locals a MOVE copies it from or to; its box is a partner's when that holds a Float of the same bits
// (mrbbc_flt_box_share), which mruby's identity of a Float, its bits, allows.
std::map<std::uint32_t, std::vector<std::uint32_t>> flt_local_partners(const std::vector<mrb::Insn> &insns,
                                                                       const std::map<std::uint32_t, Unboxed> &flt_local) {
  std::map<std::uint32_t, std::vector<std::uint32_t>> out;
  auto add = [&](std::uint32_t a, std::uint32_t b) {
    std::vector<std::uint32_t> &v = out[a];
    if (a != b && v.size() < 2 && std::find(v.begin(), v.end(), b) == v.end()) v.push_back(b);
  };
  for (const mrb::Insn &in : insns) {
    if (in.op != mrb::OP_MOVE || flt_local.count(in.args.at(0)) == 0 || flt_local.count(in.args.at(1)) == 0) continue;
    add(in.args.at(0), in.args.at(1));
    add(in.args.at(1), in.args.at(0));
  }
  return out;
}
// After L's box is made: a partner whose flag is set and whose double has the same bits takes it as its value too
void flt_local_share(Ctx &c, std::uint32_t L, const std::string &d,
                     const std::map<std::uint32_t, std::vector<std::uint32_t>> &partners,
                     const std::map<std::uint32_t, Unboxed> &flt_local) {
  const auto it = partners.find(L);
  if (it == partners.end()) return;
  for (std::uint32_t P : it->second) {
    const Unboxed &u = flt_local.at(P);
    const std::string same = c.fresh(), yes = c.fresh(), wp = c.fresh(), w = c.fresh(), dp = c.fresh();
    c.line("(if " + u.flag + " (then (let " + same + " long (call long &\"mrbbc_flt_same\" " + d + " " + u.d + "))");
    c.line("(let " + yes + " bool (ne long " + same + " (const long 0)))");
    c.line("(if " + yes + " (then (let " + wp + " (ptr " + wty() + ") (offset " + c.reg(L) + " 0)) (let " + w + " " + wty() +
           " (load " + wty() + " " + wp + ")) (let " + dp + " (ptr " + wty() + ") (offset " + c.reg(P) + " 0)) (store " + wty() +
           " " + dp + " " + w + ") (set " + u.flag + " (const bool 0))))))");
  }
}
std::string flt_local_box(Ctx &c, std::uint32_t L, const std::string &d,
                          const std::map<std::uint32_t, std::vector<std::uint32_t>> &partners) {
  const auto it = partners.find(L);
  if (it == partners.end() || it->second.empty()) return "(eval (call void &\"mrbbc_flt_box\" " + c.reg(L) + " " + d + "))";
  const std::string p = c.reg(it->second[0]), q = c.reg(it->second.size() > 1 ? it->second[1] : it->second[0]);
  return "(eval (call void &\"mrbbc_flt_box_share\" " + c.reg(L) + " " + d + " " + p + " " + q + "))";
}

// The start of an inject block that takes the accumulator unboxed (flt_blk's fpin): the staged double, when the loop staged
// one, becomes R1's unboxed Float (u, made just before), so R1's slot, which the bind fills with an older value, is not read.
std::string flt_fpin_take(Ctx &c, const Unboxed &u) {
  const std::string t = c.fresh(), f = c.fresh(), sp = c.fresh(), dp = c.fresh(), d = c.fresh();
  std::string out;
  out += "  (let " + t + " long (and long " + c.fret + " (const long 2)))\n";
  out += "  (let " + f + " bool (ne long " + t + " (const long 0)))\n";
  out += "  (set " + u.flag + " " + f + ")\n";
  out += "  (if " + f + " (then (let " + sp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_fpin_slot\"))\n";
  out += "  (let " + dp + " (ptr double) (offset " + sp + " 0))\n";
  out += "  (let " + d + " double (load double " + dp + "))\n";
  out += "  (set " + u.d + " " + d + ")))\n";
  return out;
}

void lower_irep(Shared &sh, const mrb::Irep &irep, const std::string &fname, Kind kind) {
  auto name_it = sh.method_names.find(&irep);
  const std::string mname = name_it == sh.method_names.end() ? "" : name_it->second;
  std::vector<mrb::Catch> base_catches, extra_catches;  // mixed mode (split_catches): the ensure's catches and the others
  const bool split = split_catches(irep, kind, base_catches, extra_catches);
  if (!irep.catches.empty() && !rescue_region(irep, kind) && !split && !nested_regions(irep, kind)) {
    const char *what = kind == Kind::Main ? "the main program" : kind == Kind::Method ? "a method" : kind == Kind::Class ? "a class body" : "a block";
    refuse_or_record(fname, mname, std::string("refused: ") + what + (mname.empty() ? "" : " " + mname) + " has a catch table (" + std::to_string(irep.catches.size()) + " entries" + [&] { std::string d; for (const mrb::Catch &h : irep.catches) d += " [" + std::to_string(h.type) + " " + std::to_string(h.begin) + "-" + std::to_string(h.end) + " to " + std::to_string(h.target) + "]"; return d; }() + ")");
  }
  // the parameters of the body: a method or a block takes its required and optional ones (a block with two or more splats a
  // single array argument, see the prologue); a class body takes none and has no ENTER
  Params pr;
  if (kind == Kind::Method || kind == Kind::Block) {
    if (!body_params(irep, pr) || !block_param_unread(irep, pr, kind == Kind::Method || kind == Kind::Block)) {
      refuse_or_record(fname, mname, "refused: " + fname + " has a block parameter (&b), which is not lowered yet");
    }
    if (kind == Kind::Block && pr.noblock) {
      refuse_or_record(fname, mname, "refused: " + fname + " has a &nil parameter, which a block does not lower yet");
    }
  }
  const long req = pr.req, opt = pr.opt;
  const long len = pr.len();      // the registers 1..len take the parameters
  const long bslot = pr.block_slot();  // the block slot: after the keyword hash (R(len+1)) when there are keyword parameters
  std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  const VerLoops ver = ver_loops(sh, irep, insns);  // loops versioned on their operands' types (copies appended)

  // A `class << obj` body defines singleton methods of self, and its calls on self (sclass_call: attr_* of literal symbols,
  // private, public and protected with no arguments, alias_method of literal names) are lowered as such. Its self (R0) is
  // the object, not its singleton class, so what acts on self (sclass_self_op) is refused there and in the blocks it makes,
  // except those calls, and in the body itself its defs, an alias and, in a `class << self` of a class body, a constant
  // (a constant of the singleton class). Code that does not touch self (literals, calls on other receivers, constant reads in
  // the body's lexical scope) is lowered as in any class body.
  if (sclass_home(sh, irep, kind) != nullptr) {
    std::set<std::size_t> calls;  // the indices of the instructions of the calls that are lowered
    for (std::size_t i = 0; kind == Kind::Class && i < insns.size(); ++i) {
      std::size_t first = i;
      if (sclass_call(sh, irep, insns, i, first)) {
        for (std::size_t t = first; t <= i; ++t) calls.insert(t);
      }
    }
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (calls.count(i) != 0 || !sclass_self_op(in.op)) continue;
      // define_method on self: a singleton method of the object (see the SSEND case)
      if ((in.op == mrb::OP_SSENDB || in.op == mrb::OP_SSEND) && sh.defined.count("define_method") == 0 &&
          sym_at(irep, in.args[1], in.pc) == "define_method")
        continue;
      if (kind == Kind::Class && in.op == mrb::OP_ALIAS) continue;
      if (kind == Kind::Class && in.op == mrb::OP_SETCONST && sh.sclass_self.count(&irep) != 0) continue;
      // a class or module opened in a `class << self` body of a class (CLASS or MODULE, then the EXEC of its body unless the
      // body is empty): one of the singleton class (mrbbc_class_singleton)
      if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
        auto opens = [](const mrb::Insn &o) { return o.op == mrb::OP_CLASS || o.op == mrb::OP_MODULE; };
        if (opens(in)) continue;
        if (in.op == mrb::OP_EXEC && i > 0 && opens(insns[i - 1]) && insns[i - 1].args[0] == in.args[0]) continue;
      }
      if (in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB) {
        // named, so that a report sorts it by the method (a gem's delegate, mruby's define_method, ...)
        refuse_or_record(fname, mname, std::string("refused: ") + in.name + " of method '" + sym_at(irep, in.args[1], in.pc) +
                                           "' in a class << body (whose self the lowering does not make) is not lowered yet (pc " +
                                           std::to_string(in.pc) + ")");
        continue;
      }
      refuse_or_record(fname, mname, std::string("refused: a class << body with ") + in.name +
                                         " (defs, attr_reader, attr_writer and attr_accessor of symbols, alias, alias_method of"
                                         " symbols, private, public or protected with no arguments, constants of a class << self"
                                         " and code that does not use self are lowered; pc " + std::to_string(in.pc) + ")");
    }
  }
  // A define_method body (Shared::dm_bodies) and the blocks in it run as the method's body, with its receiver as self. Its super
  // is the defined method's (mrbbc_dm_super), a zsuper CRuby's RuntimeError (mrbbc_dm_zsuper); a yield and block_given? read
  // the block of the method the body was made in, as any block's do (CRuby's), and a break in the body itself leaves the
  // method, as a lambda's does (the body is a lambda body).
  const mrb::Irep *dm_body = kind == Kind::Block ? dm_home(sh, &irep) : nullptr;
  std::set<std::size_t> starts;
  for (const mrb::Insn &in : insns) starts.insert(in.pc);
  std::set<std::size_t> ends;  // a jump may go to the end of the iseq (a fall-off return)
  ends.insert(irep.iseq.size());
  // Mixed mode (split_catches): an ensure, alone or with the rescue of its body, and further rescues (extra), each a region of
  // nested mode. The clause of an extra rescue is [its handler, the target of the jump at its region's end): its EXCEPT,
  // RESCUE and RAISEIF are lowered as nested mode's, with the error record nerr (see ntok below), not the ensure's.
  struct XClause {
    std::size_t rt, end;
  };
  std::vector<XClause> xclauses;
  // the clauses of the extra rescues, checked: "" when they are lowered, else the reason
  auto prepare_extras = [&]() -> std::string {
    xclauses.clear();
    for (const mrb::Catch &h : extra_catches) {
      std::size_t ce = 0;
      for (const mrb::Insn &in : insns) {
        if (in.pc == h.end && in.op == mrb::OP_JMP) ce = jump_target(in, s16(in.args[0]));
      }
      if (!(h.begin < h.end && h.end <= h.target && ce > h.target)) {
        return "a rescue whose clause end is not known, with an ensure, is not lowered yet";
      }
      xclauses.push_back({h.target, ce});
    }
    for (const mrb::Catch &a : extra_catches) {
      for (const mrb::Catch &b : extra_catches) {
        if (&a == &b) continue;
        const bool disjoint = a.end <= b.begin || b.end <= a.begin;
        const bool nested = (b.begin <= a.begin && a.end <= b.end) || (a.begin <= b.begin && b.end <= a.end);
        if (!disjoint && !nested) return "rescues with an ensure that are neither nested nor disjoint are not lowered yet";
      }
    }
    return "";
  };
  // the innermost clause of an extra rescue that holds pc (nullptr: none)
  auto xclause_at = [&](std::size_t pc) -> const XClause * {
    const XClause *best = nullptr;
    for (const XClause &k : xclauses) {
      if (pc >= k.rt && pc < k.end && (best == nullptr || k.end - k.rt < best->end - best->rt)) best = &k;
    }
    return best;
  };
  bool mixed = split && !extra_catches.empty();
  if (mixed) {
    const std::string why = prepare_extras();
    if (!why.empty()) {
      refuse_or_record(fname, mname, "refused: " + why);
      mixed = false;
    }
  }
  // A rescue inside an ensure (two catches) is lowered with two regions, if its shape is the one rescue_ensure_shape checks.
  // A rescue that only starts where the ensure does (`begin; v = begin x rescue y end; ...; ensure ...`) is not that shape: it
  // is an extra rescue of the ensure alone.
  RescueEnsure two_pcs;
  bool two = split && base_catches.size() == 2 && (mixed || extra_catches.empty());
  if (two) {
    const std::string why = rescue_ensure_shape(base_catches, insns, starts,
                                                [&](std::size_t pc) { return xclause_at(pc) != nullptr; }, two_pcs);
    if (!why.empty()) {
      two = false;
      extra_catches.push_back(base_catches[1]);
      base_catches.pop_back();
      const std::string why2 = prepare_extras();
      mixed = why2.empty();
      if (!mixed) refuse_or_record(fname, mname, "refused: " + why);
    }
  }
  // an ensure alone with further rescues
  const bool ensure_mixed = mixed && base_catches.size() == 1;
  if (!mixed) xclauses.clear();
  // Nested mode: several rescue catches, one region each (nested_regions), with the regions of catches inside others nested.
  const bool nest = nested_regions(irep, kind);
  // the word of a region's record that holds its error record's address (nested mode): word 64, or 88 in a block, whose
  // words 40..80 hold the block's argc, frame, home, disp, retval and rethome (emit_protect)
  const std::size_t errw = kind == Kind::Block ? 88 : 64;
  // The protected regions. A rescue (or an ensure) of the method is region 1: the body [rb, re), whose handler is at rt. Its
  // code is a separate function (fname_r) that mrbbc_protect runs. With two, region 2 is the rescue clause's [rb2, re2) (fname_r2),
  // which the handler starts before. The ensure clause is at ens (for an ensure alone, ens is the handler, rt).
  const bool rescue = two || ensure_mixed || rescue_region(irep, kind);
  const bool ensure = two || ensure_mixed || ensure_region(irep, kind);
  std::size_t rb = 0, re = 0, rt = 0, ens = 0;
  if (two) {
    rb = two_pcs.rb;
    re = two_pcs.re;
    rt = two_pcs.rt;
    ens = two_pcs.ens;
  } else if (rescue) {
    const mrb::Catch &h0 = ensure_mixed ? base_catches[0] : irep.catches[0];
    rb = h0.begin;
    re = h0.end;
    rt = h0.target;
    ens = ensure ? rt : 0;
    // a method's or a block's pc 0 is its ENTER; a class body or the main program may open the region at once
    if (!((rb > 0 || kind == Kind::Class || kind == Kind::Main) && rb < re && re <= rt) || !starts.count(rb) || !(starts.count(re) || re == irep.iseq.size()) ||
        !starts.count(rt)) {
      throw std::runtime_error("malformed: the handler of " + fname + " does not bound instructions");
    }
  }

  // The frame: the irep's registers, and the register a TDEF writes (mruby's VM has room past nregs for it, as the class
  // bodies that define methods show, where TDEF writes R(1) with nregs 1).
  // mruby's codegen does not count every register a call names: a zsuper in a class body is `LOADNIL 2` and `SUPER 1 0` with
  // nregs 2 (vm.c's stack has room past nregs), so the frame has a few registers past the irep's count.
  unsigned frame_regs = irep.nregs + kRegSlack;
  for (const mrb::Insn &in : insns) {
    if (in.op == mrb::OP_TDEF && in.args[0] + 1u > frame_regs) frame_regs = in.args[0] + 1u;
  }
  // a method and a block keep their block in R(bslot), where the VM's caller leaves it (a zsuper or a super reads it from there)
  if ((kind == Kind::Method || kind == Kind::Block) && frame_regs < static_cast<unsigned>(bslot) + 1u) {
    frame_regs = static_cast<unsigned>(bslot) + 1u;
  }
  // a rest parameter that does not escape (vrest_plan): its elements and a call vector's scratch in registers past the others
  VrestPlan vrest = vrest_plan(sh, irep, kind, pr);
  if (vrest.on) vrest.ext = frame_regs, frame_regs += kVrestMax + 2;

  Ctx c(sh, irep, kind, frame_regs);
  c.vrest_ext = vrest.ext;
  if (kind == Kind::Method && multi_ret(sh, irep) != 0) {
    c.mret = c.fresh();
  }
  if (kind == Kind::Method && flt_ret(sh, irep)) c.fret = c.fresh();
  if (kind == Kind::Method) sret_setup(c, irep);  // (objects a callee makes in its caller's slot)
  if (kind == Kind::Block && flt_blk(sh, irep).ret) c.fret = c.fresh();  // (Float block results)
  if (kind == Kind::Method && c.fret.empty() && fret_reader_body(irep)) c.fret = c.fresh();  // (Float readers)
  emit_vargs_fill(c, sh, irep);
  // a method, the main program, a class body or a block whose own closures keep its frame: the frame is on the heap, owned by the record, so
  // the closures outlive the call. Its regions (rescue, ensure, nested catches) run in functions that take the frame from the
  // protect record (emit_protect), which names the frame as the body does, so they use the heap frame too.
  // builtin iterators run as loops here (iter_inline): their BLOCK is made only on the call's other path, and a frame whose
  // every closure is such a block stays on the stack (iter_stack_frame)
  std::map<std::size_t, IterSite> iter_sites = iter_inline_sites(sh, irep, insns, kind);
  std::set<std::size_t> iter_blocks;
  for (const auto &e : iter_sites) iter_blocks.insert(e.second.block_pc);
  const std::set<std::size_t> clo_reuse = clo_reuse_sites(sh, irep, insns);  // lambdas reused in a loop
  c.heap = makes_frame_closure(irep) && !iter_stack_frame(irep, vrest_stack_sites(iter_sites, vrest)) &&
           !iter_open_frame(c, irep, iter_sites);
  if (!c.heap && !c.open_frame && kind != Kind::Class && iter_open_below(sh, irep)) c.open_frame = true;  // (map frames of blocks)
  if (c.heap && kind == Kind::Block) sh.heap_blocks.insert(number_of(sh.block_ids, irep, "block"));
  for (unsigned i = 0; i < frame_regs; ++i) {
    c.line("(let " + c.reg(i) + " (ptr unsigned_char) (offset $\"frame\" " + num(kV() * i) + "))");
  }
  if (pr.kd != 0) c.kdict = static_cast<unsigned>(len + 1);
  if (kind == Kind::Method || kind == Kind::Block) {
    // R(0) is self. mrbbc_bind writes the parameters as vm.c's ENTER binds them: R(1..len) and the keyword hash R(len+1) when
    // there are keyword parameters, from the arguments the call gave (argv[1..argc] and, for a method, the keyword flag %4).
    // It returns the count of optional parameters given, which the ENTER jumps choose the defaults by. A method's arguments are
    // checked by the runtime (mrbbc_find); a block's are not (non-strict, and a splatted array argument is one of them).
    const bool method = kind == Kind::Method;
    if (!method || c.heap) c.line("(copy " + vsize() + " " + c.reg(0) + " %1)");
    // vm.c's ENTER for a `&nil` parameter: a block given to the method is an ArgumentError (before the parameters are bound)
    if (pr.noblock) c.line("(eval (call void &\"mrbbc_noblock\" %2))");
    c.given = c.fresh();
    // a define_method body of keyword parameters takes the keywords of the method's call (mrbbc_dm_kw, from mrbbc_dm_call)
    std::string kwop = method ? "%4" : "(const long 0)";
    // and so does any block of keyword parameters that instance_exec runs with keywords (mrbbc_instance_exec_kw); the flag is 0
    // for any other yield
    if (!method && pr.kd != 0) {
      kwop = c.fresh();
      c.line("(let " + kwop + " long (call long &\"mrbbc_dm_kw\"))");
    }
    const unsigned long strict_f = (method || sh.dm_bodies.count(&irep) != 0 || sh.lambda_bodies.count(&irep) != 0) ? 1UL : 0UL;
    const unsigned long fast_f = fast_params(pr) ? 1UL : 0UL;
    const unsigned long shape = static_cast<unsigned long>(req & 0x3f) |
                                (static_cast<unsigned long>(opt & 0x3f) << 6) |
                                (static_cast<unsigned long>(pr.post & 0x3f) << 12) |
                                (static_cast<unsigned long>(pr.rest & 1) << 18) |
                                (static_cast<unsigned long>(pr.kd & 1) << 19) |
                                (strict_f << 20) |
                                (fast_f << 21);
    if (vrest.on) {
      // a rest parameter that is not made (vrest_plan): its count, and its elements in the extra registers
      c.line("(let " + c.given + " long (call long &\"mrbbc_vrest_bind\" " + c.reg(1) + " " + c.reg(vrest.ext) + " %1 %3 " +
             kwop + " (const long " + std::to_string(shape) + ")))");
    } else if (method && !c.heap && !pr.noblock) {
      c.enter_given = c.given;
      c.enter_shape = shape;
    } else {
      c.line("(let " + c.given + " long (call long &\"mrbbc_bind\" " + c.reg(1) + " %1 " + (method ? "%3" : "%2") + " " +
             kwop + " (const long " + std::to_string(shape) + ")))");
    }
    if (method) c.line("(copy " + vsize() + " " + c.reg(static_cast<unsigned>(bslot)) + " %2)");
    // a block's &b: the block its yield was handed (`pr.call(args) { }`, mrbbc_call_any_blk), else nil (mrbbc_blk_param)
    if (!method && pr.blk) c.line("(eval (call void &\"mrbbc_blk_param\" " + c.reg(static_cast<unsigned>(bslot)) + "))");
    pblk_entry_prologue(c, irep, kind);  // a second entry reads its block's record (pblk_*)
  }
  if (kind == Kind::Class) {
    // R(0) is self; a class body takes no parameters
    c.line("(copy " + vsize() + " " + c.reg(0) + " %1)");
  }
  if (kind == Kind::Main) {
    // R(0) is the main object, self of the top level (mruby's main: an Object that prints as "main")
    c.line("(eval (call void &\"mrbbc_main_object\" " + c.reg(0) + "))");
    // mrbgem layers: the classes of the removed gems (their constants NameError), and the methods of the removed gems a
    // dynamic send or respond_to? of a program symbol may name, with their tokens: static tables (gem_name_table), sorted
    // by name, handed to the runtime in one call (mrbbc_gem_tables)
    if (sh.gems) {
      std::vector<std::string> hidden(sh.gems->hidden_classes().begin(), sh.gems->hidden_classes().end());
      std::vector<std::pair<std::string, std::string>> layers;
      for (const std::string &name : sh.program_syms) {
        const std::string &tokens = sh.gems->tokens(name);
        if (!tokens.empty()) layers.emplace_back(name, " " + tokens + " ");
      }
      std::sort(hidden.begin(), hidden.end());
      hidden.erase(std::unique(hidden.begin(), hidden.end()), hidden.end());
      std::sort(layers.begin(), layers.end());
      layers.erase(std::unique(layers.begin(), layers.end(), [](const auto &a, const auto &b) { return a.first == b.first; }),
                   layers.end());
      if (!hidden.empty() || !layers.empty()) {
        std::vector<std::string> names, tokens;
        for (const auto &l : layers) {
          names.push_back(l.first);
          tokens.push_back(l.second);
        }
        // an empty table's operand is the other table's address: the runtime reads none of a table of 0 names, and
        // not every backend takes a null pointer operand (pathb-c-emit.rb)
        std::string h = gem_name_table(sh, "mrbbc_gemh", hidden), n = gem_name_table(sh, "mrbbc_gemn", names),
                    t = gem_name_table(sh, "mrbbc_gemt", tokens);
        if (hidden.empty()) h = n;
        if (layers.empty()) n = t = h;
        c.line("(eval (call void &\"mrbbc_gem_tables\" " + h + " (const long " + std::to_string(hidden.size()) + ") " + n +
               " " + t + " (const long " + std::to_string(layers.size()) + ")))");
      }
    }
  }
  // a class block (Shared::class_blocks) has a class body's default visibility, public at its start
  if (kind == Kind::Block && sh.class_blocks.count(&irep) != 0) {
    c.add_slot("visibility", kV());
    store_int_const(c, "$\"visibility\"", 0);
  }
  if (kind == Kind::Main || kind == Kind::Class) {
    c.add_slot("visibility", kV());
    if (kind == Kind::Main) store_int_const(c, "$\"visibility\"", 1);
  }
  // The ensure clause's trailing RETURN: the first RETURN after the first RAISEIF at or past the ensure clause. The clause's
  // normal path ends with it; a return out of the body reaches it with retpend set and keeps the value already in ret.
  // A block's ensure clause is entered with the RAISEIF that ends it (the first past the handler): the code after that
  // RAISEIF runs only for a pending return or break, which leaves at once (emit_pending_exit), so no trailing RETURN is needed.
  std::size_t ensure_end = 0, ensure_raise = 0;
  if (ensure) {
    bool past_raise = false;
    for (const mrb::Insn &in : insns) {
      if (in.pc < ens) continue;
      // (the RAISEIF of a rescue in the ensure clause, mixed mode, is that rescue's)
      if (in.op == mrb::OP_RAISEIF && ensure_raise == 0 && xclause_at(in.pc) == nullptr) ensure_raise = in.pc, past_raise = true;
      else if (past_raise && kind != Kind::Block && (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK)) {
        ensure_end = in.pc;
        break;
      }
    }
    // A method whose code after the clause ends with no RETURN (a RETNIL past a loop the ensure is in) has no trailing RETURN:
    // ensure_end stays 0, and a pending return leaves at the clause's RAISEIF (emit_pending_exit), as a block's does.
    if (ensure_raise == 0) throw std::runtime_error("malformed: the ensure handler of " + fname + " has no raise");
  }
  // A jump out of a rescue inside an ensure (a method, two regions): the bodies jump past the ensure clause, and the clause runs
  // first. The jump is held in retpend as target + 2 (0 and 1 are the normal exit and a return) and the clause's exit jump, the
  // one after its RAISEIF (pend_leave), takes it. pend_targets are the targets outside the construct that a body jumps to.
  std::size_t pend_leave = 0;
  std::set<std::size_t> pend_targets;
  // A jump out of an ensure-protected body (a method or a block, with a rescue as well or the ensure alone) and the main
  // program's ensure alone: the body's break or next past the clause is held the same way, and the clause's exit jump
  // (after its RAISEIF) takes it.
  if (((two || ensure) && (kind == Kind::Method || kind == Kind::Block)) || (ensure && !two && kind == Kind::Main)) {
    // (the ensure alone's clause may fall through to the code after it: its exit is that instruction, any op)
    for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
      if (insns[i].pc == ensure_raise && (insns[i + 1].op == mrb::OP_JMP || !two)) pend_leave = insns[i + 1].pc;
    }
    std::size_t leave_end = 0;  // the end of the clause's exit jump: a target at or past it is outside the construct
    for (const mrb::Insn &in : insns) {
      if (pend_leave != 0 && in.pc == pend_leave) leave_end = in.pc + in.len;
    }
    for (const mrb::Insn &in : insns) {
      if (pend_leave == 0 || in.pc < rb || in.pc >= ens) continue;
      if (in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW && in.op != mrb::OP_JMPIF && in.op != mrb::OP_JMPNOT) continue;
      const std::size_t t = jump_target(in, s16(in.args[0]));
      if (t < rb || t >= leave_end) pend_targets.insert(t);
    }
  }
  Ctx &oc = c;
  // A protected region keeps a pending return or break in this frame while its ensure clause runs (retval holds the
  // value, a root of the collector; rethome the home, a word); the region's epilogue writes them (root_frame).
  if (rescue || nest) c.add_slot("retval", kV());
  // The register frame in the region: the function's own (fpv), where its registers are. The region's `$"frame"` is its
  // slot of collector roots, not the frame, so the body's `$"frame"` (a block's creator frame, a unwind's identity) is fpv.
  const std::string kData = "%90000";  // the region function's parameter: its data record
  Region reg1, reg2, reg3;
  reg1.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  reg2.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  reg3.ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
  for (Ctx *rc : {reg1.ctx.get(), reg2.ctx.get(), reg3.ctx.get()}) {
    rc->given = c.given;
    rc->kdict = c.kdict;
  }
  std::vector<Region *> regions;  // the regions of this irep, in pc order
  // nested mode: one region per catch; its parent is the smallest region containing it (none: the function), and its depth the
  // number of its ancestors. The record slot of its protect call is rec (rdata_<begin>), its error pointer local is errp.
  std::vector<std::unique_ptr<Region>> owned;
  if (nest) {
    for (const mrb::Catch &h : irep.catches) {
      auto r = std::make_unique<Region>();
      r->begin = h.begin;
      r->end = h.end;
      r->fail = h.target;
      r->fn = fname + "_r" + std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->dispatch = "\"rs" + std::to_string(h.begin) + "_" + std::to_string(owned.size()) + "\"";
      r->rec = "rdata_" + std::to_string(h.begin);
      r->errp = "%" + std::to_string(80000 + h.begin);  // a local of the region's own function (numbered apart from registers)
      r->ens = h.type == 1;
      r->tag = std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
      r->ctx->given = c.given;
      r->ctx->kdict = c.kdict;
      owned.push_back(std::move(r));
    }
    for (auto &r : owned) {
      for (auto &p : owned) {
        if (p.get() == r.get() || !(p->begin <= r->begin && r->end <= p->end)) continue;
        if (r->parent == nullptr || p->end - p->begin < r->parent->end - r->parent->begin) r->parent = p.get();
      }
      for (const Region *q = r->parent; q != nullptr; q = q->parent) ++r->depth;
      regions.push_back(r.get());
    }
  }
  if (rescue) {
    reg1.begin = rb;
    reg1.end = re;
    reg1.fail = rt;  // a raise in the body goes to the handler (for an ensure alone, to the ensure clause, which is rt)
    reg1.fn = fname + "_r";
    reg1.dispatch = "\"rs" + std::to_string(rb) + "\"";
    regions.push_back(&reg1);
  }
  if (two) {
    reg2.begin = two_pcs.rb2;
    reg2.end = two_pcs.re2;
    reg2.fail = ens;  // a raise in the rescue clause runs the ensure clause with the error pending
    reg2.fn = fname + "_r2";
    reg2.dispatch = "\"rs" + std::to_string(two_pcs.rb2) + "\"";
    regions.push_back(&reg2);
    if (two_pcs.els != 0) {
      // the else clause [els, ens): its own region, whose raise runs the ensure clause with the error pending, as the rescue
      // clause's does (in mruby the ensure catch covers it); the body's exit jump enters it
      reg3.begin = two_pcs.els;
      reg3.end = ens;
      reg3.fail = ens;
      reg3.fn = fname + "_r3";
      reg3.dispatch = "\"rs" + std::to_string(two_pcs.els) + "\"";
      regions.push_back(&reg3);
    }
  }
  // Mixed mode: the extra rescues are regions of nested mode after the ensure's own (base) regions, so a protect call of a base
  // region comes before that of an extra region that starts at the same pc. A base region gets an error pointer too (errp): the
  // record of its extra regions' errors, which is nerr, not the ensure's rerr.
  std::vector<Region *> base_regions(regions.begin(), regions.end());
  // A rescue around the whole ensure (`begin; begin b ensure e end; rescue; h; end`, or a method's rescue around it): the
  // smallest extra region that holds every base region and the ensure clause up to its exit is the ensure's host. The base
  // regions are its children: their protect calls, their dispatch, the ensure clause and its exit checks are in the host's
  // function, which reaches the function's records (retpend, rdata, rerr, retval, rethome) through words 96 to 112 of its
  // record and 72, 80 (carriers below). A raise out of the ensure clause leaves the host to its handler; a held exit (a return,
  // a break or next past the clause) leaves the host through its trampolines (a return is the host's status 1).
  Region *host = nullptr;
  std::set<const Region *> carriers;  // the host and the extra regions around it: their records carry the function's records
  if (mixed) {
    for (Region *b : base_regions) b->errp = "%" + std::to_string(80000 + b->begin);
    std::vector<Region *> xs;
    for (const mrb::Catch &h : extra_catches) {
      auto r = std::make_unique<Region>();
      r->begin = h.begin;
      r->end = h.end;
      r->fail = h.target;
      r->fn = fname + "_r" + std::to_string(h.begin) + "_" + std::to_string(owned.size());
      r->dispatch = "\"rs" + std::to_string(h.begin) + "_" + std::to_string(owned.size()) + "\"";
      r->rec = "rdata_" + std::to_string(h.begin);
      r->errp = "%" + std::to_string(80000 + h.begin);
      r->ctx = std::make_unique<Ctx>(sh, irep, kind, frame_regs);
      r->ctx->given = c.given;
      r->ctx->kdict = c.kdict;
      xs.push_back(r.get());
      owned.push_back(std::move(r));
    }
    // the base handlers' own instructions (EXCEPT, RAISEIF) are in no extra region
    std::vector<std::size_t> base_handler_pcs{rt, ens, ensure_raise};
    if (two) base_handler_pcs.push_back(two_pcs.nomatch);
    // the construct's extent: its first pc to the end of the ensure clause's RAISEIF
    std::size_t lo = SIZE_MAX, hi = 0;
    for (Region *b : base_regions) lo = std::min(lo, b->begin), hi = std::max(hi, b->end);
    for (const mrb::Insn &in : insns) {
      if (in.pc == ensure_raise) hi = std::max(hi, in.pc + in.len);
    }
    for (Region *r : xs) {
      // a block's ensure clause leaves with a held exit at its RAISEIF, which a host does as a method's (emit_pending_exit)
      if (r->begin <= lo && hi <= r->end && xclause_at(lo) == nullptr && xclause_at(ensure_raise) == nullptr &&
          (host == nullptr || r->end - r->begin < host->end - host->begin)) {
        host = r;
      }
    }
    if (host != nullptr) {
      for (Region *r : xs) {
        if (r->begin <= host->begin && host->end <= r->end) carriers.insert(r);
      }
    }
    for (Region *r : xs) {
      if (carriers.count(r) != 0) continue;
      for (Region *b : base_regions) {
        const bool inside = b->begin <= r->begin && r->end <= b->end, disjoint = r->end <= b->begin || b->end <= r->begin;
        if (!inside && !disjoint) {
          throw Refused("refused: a rescue across the regions of an ensure (pc " + std::to_string(r->begin) + " to " +
                        std::to_string(r->end) + ") is not lowered yet");
        }
      }
      for (std::size_t h : base_handler_pcs) {
        if ((h >= r->begin && h < r->end) || xclause_at(h) != nullptr) {
          throw Refused("refused: a rescue around the clauses of an ensure (pc " + std::to_string(r->begin) + " to " +
                        std::to_string(r->end) + ") is not lowered yet");
        }
      }
    }
    std::vector<Region *> all(base_regions);
    all.insert(all.end(), xs.begin(), xs.end());
    for (Region *r : xs) {
      // the parent: the smallest region (an extra one, or one of the ensure's) that holds it
      for (Region *p : all) {
        if (p == r || !(p->begin <= r->begin && r->end <= p->end)) continue;
        if (r->parent == nullptr || p->end - p->begin < r->parent->end - r->parent->begin) r->parent = p;
      }
    }
    if (host != nullptr) {
      // the base regions are the host's children (an extra region inside a base one already has the base as its parent)
      for (Region *b : base_regions) b->parent = host;
      for (Region *b : base_regions) {
        for (const Region *q = b->parent; q != nullptr; q = q->parent) ++b->depth;
      }
    }
    for (Region *r : xs) {
      for (const Region *q = r->parent; q != nullptr; q = q->parent) ++r->depth;
      regions.push_back(r);
    }
  }
  // the code the ensure's machinery is in: the host's function, or the function's own
  Ctx &hc = host != nullptr ? *host->ctx : oc;
  // The region holding pc, or nullptr for the code of the function (oc).
  auto region_at = [&](std::size_t pc) -> Region * {
    Region *best = nullptr;
    for (Region *r : regions) {
      if (pc >= r->begin && pc < r->end && (best == nullptr || r->end - r->begin < best->end - best->begin)) best = r;
    }
    return best;
  };
  // several_ensures: each ensure's clause is EXCEPT R(a) at its target, then the clause's code, then the first RAISEIF R(a) past
  // it (mruby's codegen keeps R(a) for the clause: a construct nested in the clause uses higher registers). The clause is in the
  // region's parent, whose function holds its records (esave, the root eexc).
  std::vector<std::pair<std::size_t, std::size_t>> ensure_clauses;  // [target, the end of the RAISEIF) of each ensure
  for (Region *r : nest ? regions : std::vector<Region *>()) {
    if (!r->ens) continue;
    const mrb::Insn *ex = nullptr;
    for (const mrb::Insn &in : insns) {
      if (in.pc == r->fail) ex = &in;
    }
    if (ex == nullptr || ex->op != mrb::OP_EXCEPT) throw std::runtime_error("malformed: an ensure clause of " + fname + " does not start with EXCEPT");
    r->ereg = ex->args[0];
    r->elen = ex->len;
    std::size_t end = 0;
    for (const mrb::Insn &in : insns) {
      if (in.pc <= r->fail || r->eraise != 0) continue;
      if ((in.op == mrb::OP_EXCEPT || in.op == mrb::OP_RAISEIF) && in.args[0] == r->ereg) {
        if (in.op == mrb::OP_EXCEPT) throw Refused("refused: an ensure clause that reuses its EXCEPT register is not lowered yet (pc " + std::to_string(in.pc) + ")");
        r->eraise = in.pc;
        end = in.pc + in.len;
      }
    }
    if (r->eraise == 0) throw std::runtime_error("malformed: the ensure handler of " + fname + " has no raise");
    if (region_at(r->eraise) != r->parent || region_at(r->fail) != r->parent) {
      throw Refused("refused: an ensure clause outside its protected region's parent (pc " + std::to_string(r->fail) + ")");
    }
    for (const Region *q : regions) {
      if (q->begin < end && r->fail < q->end && !(r->fail <= q->begin && q->end <= end) && !(q->begin <= r->fail && end <= q->end)) {
        throw Refused("refused: a protected region across an ensure clause (pc " + std::to_string(q->begin) + ")");
      }
    }
    ensure_clauses.push_back({r->fail, end});
    Ctx &pcx = r->parent != nullptr ? *r->parent->ctx : oc;
    pcx.add_slot("eexc_" + r->tag, kV());
  }
  // the ensure (several_ensures) whose clause starts or ends at pc: its EXCEPT or its RAISEIF
  auto ensure_at = [&](std::size_t pc) -> const Region * {
    for (const Region *r : regions) {
      if (r->ens && (r->fail == pc || r->eraise == pc)) return r;
    }
    return nullptr;
  };
  // The code of a rescue clause is [rt, clause_end): for a single rescue, the body's exit jump at re goes past the clause, to
  // the code after the begin block, which is where the clause ends (0 when the body has no such jump, and the clause is not
  // known); with two regions (a rescue inside an ensure), the clause ends at the ensure clause. A bare `raise` in the clause
  // re-raises the rescued error (rerr, which mrbbc_protect recorded), as CRuby's raise re-raises $!.
  std::size_t clause_end = 0;
  if (two) {
    clause_end = two_pcs.els != 0 ? two_pcs.els : ens;
  } else if (rescue) {
    for (const mrb::Insn &in : insns) {
      if (in.pc == re && in.op == mrb::OP_JMP) clause_end = jump_target(in, s16(in.args[0]));
    }
    if (clause_end <= rt) clause_end = 0;
  }

  // $! (mrbbc_errinfo_*): a rescue clause [rt, end) pushes its exception when it starts (EXCEPT) and pops on every edge that leaves
  // it: a jump to a pc outside, a return, a break, and the fall-through at its end (pops). A raise out of it is undone by
  // mrbbc_protect. A single rescue has one clause; nested mode (nested_regions) has one per catch, and a clause inside another is
  // popped by the edges that leave each. Two regions (a rescue inside an ensure) and a clause whose end is unknown are not covered:
  // $! there is refused.
  const bool single = rescue && !two && !ensure && clause_end != 0;
  // An ensure alone in a method or the main program: its clause [rt, the end of its RAISEIF) pushes the pending error when the body
  // raised, or the $! the clause started with otherwise (mrbbc_ensure_enter, at EXCEPT), and pops on the same edges as a rescue's
  // clause. A block's ensure keeps its own pending exits, and is refused.
  // (rescue is also true for an ensure alone, rescue_region takes a type 1 catch too: the ensure alone is `ensure && !two`)
  const bool ensure_pops = ensure && !two && kind != Kind::Block && ensure_raise != 0;
  if (ensure_pops) {
    for (const mrb::Insn &in : insns) {
      if (in.pc == ensure_raise) clause_end = in.pc + in.len;
    }
  }
  const bool clause_pops = single || ensure_pops;
  // Nested mode (several rescue catches, nested_regions): every catch's clause is tracked the same way. A catch whose body has no
  // exit jump past its clause has an unknown end: its $! and bare raise are refused (unknown_rt, the lowest such handler).
  struct Clause {
    std::size_t rt, end;
  };
  std::vector<Clause> clauses;
  std::size_t unknown_rt = SIZE_MAX;
  if (clause_pops) clauses.push_back({rt, clause_end});
  else if (rescue && !two && !ensure) unknown_rt = rt;
  if (nest) {
    for (const Region *r : regions) {
      if (r->ens) continue;  // an ensure's clause tracks no $! (it is refused there, see GETGV)
      std::size_t ce = 0;
      for (const mrb::Insn &in : insns) {
        if (in.pc == r->end && in.op == mrb::OP_JMP) ce = jump_target(in, s16(in.args[0]));
      }
      if (ce > r->fail) clauses.push_back({r->fail, ce});
      else unknown_rt = std::min(unknown_rt, r->fail);
    }
  }
  // mixed mode: the extra rescues' clauses (their ends are known, see xclauses)
  for (const XClause &k : xclauses) clauses.push_back({k.rt, k.end});
  // The error record of nested mode's regions: rerr in nested mode; in mixed mode nerr, apart from the ensure's rerr (a rescue
  // in the ensure's body must not leave its error for the ensure clause, nor one in the clause clear the pending error). With
  // a rescue inside the ensure it is rsave, which holds the body's error only until the rescue clause's class tests are done
  // (a bare raise in that clause, which reads it later, is refused when an extra rescue is in the clause). The frame roots
  // rerr and this record (mrbbc_error_roots).
  const std::string ntok = mixed ? (two ? "$\"rsave\"" : "$\"nerr\"") : "$\"rerr\"";
  // the pops of an edge from pc to `to` (SIZE_MAX: a leave of the function): one for each clause the edge leaves
  auto pops = [&](std::size_t from, std::size_t to) {
    int n = 0;
    for (const Clause &k : clauses) {
      const bool in_from = from >= k.rt && from < k.end;
      const bool in_to = to != SIZE_MAX && to >= k.rt && to < k.end;
      if (in_from && !in_to) ++n;
    }
    return n;
  };
  auto emit_pops = [](Ctx &c, int n) {
    for (int i = 0; i < n; ++i) c.line("(eval (call void &\"mrbbc_errinfo_pop\"))");
  };
  // several_ensures: $! (and a bare raise) in an ensure clause, outside a rescue clause in it, is the pending error, which
  // the clause does not push: refused
  auto ensure_errinfo_unknown = [&](std::size_t pc) {
    for (const auto &e : ensure_clauses) {
      if (pc < e.first || pc >= e.second) continue;
      bool rescued = false;
      for (const Clause &k : clauses) rescued = rescued || (k.rt >= e.first && k.rt <= pc && pc < k.end);
      if (!rescued) return true;
    }
    return false;
  };
  auto clause_starts_at = [&](std::size_t pc) {
    for (const Clause &k : clauses) {
      if (k.rt == pc) return true;
    }
    return false;
  };

  // The protect call of a region (in oc): the data record gets the status (0) and the function's frame, ret, argv, blk, argc
  // and kw, then mrbbc_protect runs the region. A raise goes to r.fail; otherwise dispatch (r.dispatch, after the loop).
  auto emit_protect = [&](const Region &r, Ctx &oc) {
    auto at = [&](std::size_t off) {
      const std::string q = oc.fresh();
      oc.line("(let " + q + " (ptr unsigned_char) (offset $\"rdata\" " + num(off) + "))");
      return q;
    };
    oc.line("(store long " + at(0) + " (const long 0))");
    const std::string fr = oc.fresh();
    oc.line("(let " + fr + " (ptr unsigned_char) (offset $\"frame\" 0))");
    oc.line("(store (ptr unsigned_char) " + at(16) + " " + fr + ")");
    oc.line("(store (ptr (struct \"MV\")) " + at(24) + " %0)");
    // A main program has no argument vector, block, count or keyword flag: the region reads none of them (it has no
    // block, and its arguments are the program's none), so they are the ret slot (a valid pointer) and zeros.
    const bool top = kind == Kind::Main;
    oc.line("(store (ptr (struct \"MV\")) " + at(32) + " " + (top ? std::string("%0") : std::string("%1")) + ")");
    if (kind == Kind::Block) {
      // a block's words: argc (%2), the creator's frame (%3), its home (%4) and disp (%5); then the addresses of the slots a
      // pending return or break is held in (retval, rethome: the region's epilogue writes them, see root_frame)
      oc.line("(store long " + at(40) + " %2)");
      oc.line("(store (ptr (struct \"MV\")) " + at(48) + " %3)");
      oc.line("(store (ptr (struct \"MV\")) " + at(56) + " %4)");
      oc.line("(store (ptr (struct \"MV\")) " + at(64) + " %5)");
    } else if (kind == Kind::Class) {
      // a class body's words: blk (%2), and the address of its visibility slot, which the region's defs read ($"visibility"
      // in a region function is word 48, see the region functions)
      oc.line("(store (ptr (struct \"MV\")) " + at(40) + " %2)");
      oc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      oc.line("(store long " + at(56) + " (const long 0))");
    } else {
      oc.line("(store (ptr (struct \"MV\")) " + at(40) + " " + (top ? std::string("%0") : std::string("%2")) + ")");
      if (top) {
        // the main program's word 48 is the address of its visibility slot, which the region's defs read (as a class body's)
        oc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      } else {
        oc.line("(store long " + at(48) + " %3)");
      }
      oc.line("(store long " + at(56) + " " + (top ? std::string("(const long 0)") : std::string("%4")) + ")");
    }
    {
      const std::string rv = oc.fresh(), rh = oc.fresh();
      oc.line("(let " + rv + " (ptr unsigned_char) (offset $\"retval\" 0))");
      oc.line("(store (ptr unsigned_char) " + at(72) + " " + rv + ")");
      oc.line("(let " + rh + " (ptr unsigned_char) (offset $\"rethome\" 0))");
      oc.line("(store (ptr unsigned_char) " + at(80) + " " + rh + ")");
    }
    if (ensure) {
      // no return out of the body is pending yet (the handler's trailing RETURN checks it)
      const std::string rp = oc.fresh();
      oc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
      oc.line("(store long " + rp + " (const long 0))");
    }
    if (two && &r == &reg2) {
      // the rescue clause's region: the address of rsave (the rescued error, word 8), which a bare raise in it re-raises
      oc.line("(store (ptr unsigned_char) " + at(8) + " $\"rsave\")");
    }
    // mixed mode: the error record of the extra regions inside this one
    if (mixed) oc.line("(store (ptr unsigned_char) " + at(errw) + " " + ntok + ")");
    const std::string pd = oc.fresh(), pe = oc.fresh(), ps = oc.fresh(), okf = oc.fresh();
    oc.line("(let " + pd + " (ptr unsigned_char) (offset $\"rdata\" 0))");
    oc.line("(let " + pe + " (ptr unsigned_char) (offset $\"rerr\" 0))");
    oc.line("(let " + ps + " int (call int &\"mrbbc_protect\" &\"" + r.fn + "\" " + pd + " " + pe + "))");
    // mrbbc_protect returns 1 when the region completed and 0 when it raised (its error is in rerr)
    oc.line("(let " + okf + " bool (eq int " + ps + " (const int 1)))");
    oc.line("(if " + okf + " (then (goto " + r.dispatch + ")))");
    oc.line("(goto " + lbl(r.fail) + ")");
  };

  // nested mode: the protect call of region r is in its parent's function (the outer function, or the parent region's own
  // function, whose record r's words are copied into the parent's %0..%4 by emit_protect). The error record is the outer
  // function's rerr, handed down as word 64 of each record, so a region's handler reads the same record (errp).
  auto emit_protect_nested = [&](const Region &r) {
    Ctx &pc = r.parent != nullptr ? *r.parent->ctx : oc;
    const bool in_fn = r.parent == nullptr;
    if (region_at(r.fail) != r.parent) {
      throw Refused("refused: a handler outside its protected region's parent (pc " + std::to_string(r.fail) + ")");
    }
    auto at = [&](std::size_t off) {
      const std::string q = pc.fresh();
      pc.line("(let " + q + " (ptr unsigned_char) (offset $\"" + r.rec + "\" " + num(off) + "))");
      return q;
    };
    pc.line("(store long " + at(0) + " (const long 0))");
    const std::string fr = pc.fresh();
    pc.line("(let " + fr + " (ptr unsigned_char) (offset $\"frame\" 0))");
    pc.line("(store (ptr unsigned_char) " + at(16) + " " + fr + ")");
    pc.line("(store (ptr (struct \"MV\")) " + at(24) + " %0)");
    const bool top = kind == Kind::Main;
    pc.line("(store (ptr (struct \"MV\")) " + at(32) + " " + (top ? std::string("%0") : std::string("%1")) + ")");
    if (kind == Kind::Block) {
      // a block's words (emit_protect): argc (%2), the creator's frame (%3), home (%4), disp (%5), then the addresses of retval
      // and rethome: the block function's slots, or the parent region's own words 72 and 80 (its data record, kData)
      pc.line("(store long " + at(40) + " %2)");
      pc.line("(store (ptr (struct \"MV\")) " + at(48) + " %3)");
      pc.line("(store (ptr (struct \"MV\")) " + at(56) + " %4)");
      pc.line("(store (ptr (struct \"MV\")) " + at(64) + " %5)");
    } else if (kind == Kind::Class) {
      pc.line("(store (ptr (struct \"MV\")) " + at(40) + " %2)");
      pc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      pc.line("(store long " + at(56) + " (const long 0))");
    } else {
      pc.line("(store (ptr (struct \"MV\")) " + at(40) + " " + (top ? std::string("%0") : std::string("%2")) + ")");
      if (top) {
        // the main program's word 48 is the address of its visibility slot, which the region's defs read (as a class body's)
        pc.line("(store (ptr unsigned_char) " + at(48) + " $\"visibility\")");
      } else {
        pc.line("(store long " + at(48) + " %3)");
      }
      pc.line("(store long " + at(56) + " " + (top ? std::string("(const long 0)") : std::string("%4")) + ")");
    }
    {
      const std::string rv = pc.fresh(), rh = pc.fresh();
      if (in_fn) {
        pc.line("(let " + rv + " (ptr unsigned_char) (offset $\"retval\" 0))");
        pc.line("(let " + rh + " (ptr unsigned_char) (offset $\"rethome\" 0))");
      } else {
        const std::string qv = pc.fresh(), qh = pc.fresh();
        pc.line("(let " + qv + " (ptr (ptr unsigned_char)) (offset " + kData + " 72))");
        pc.line("(let " + rv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qv + "))");
        pc.line("(let " + qh + " (ptr (ptr unsigned_char)) (offset " + kData + " 80))");
        pc.line("(let " + rh + " (ptr unsigned_char) (load (ptr unsigned_char) " + qh + "))");
      }
      pc.line("(store (ptr unsigned_char) " + at(72) + " " + rv + ")");
      pc.line("(store (ptr unsigned_char) " + at(80) + " " + rh + ")");
    }
    if (carriers.count(&r) != 0) {
      // the ensure's host or a region around it: the addresses of the function's retpend, rdata and rerr (in a carrier's
      // parent that is a carrier itself, the tokens are its own words, see the region functions)
      for (const auto &[tok, off] : std::vector<std::pair<std::string, std::size_t>>{{"retpend", 96}, {"rdata", 104}, {"rerr", 112}}) {
        const std::string v = pc.fresh();
        pc.line("(let " + v + " (ptr unsigned_char) (offset $\"" + tok + "\" 0))");
        pc.line("(store (ptr unsigned_char) " + at(off) + " " + v + ")");
      }
    }
    const std::string errsrc = in_fn ? ntok : r.parent->errp;
    const std::string pd = pc.fresh(), pe = pc.fresh(), ps = pc.fresh(), okf = pc.fresh(), eword = pc.fresh();
    pc.line("(let " + pd + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
    pc.line("(let " + pe + " (ptr unsigned_char) (offset " + errsrc + " 0))");
    pc.line("(let " + eword + " (ptr unsigned_char) (offset $\"" + r.rec + "\" " + std::to_string(errw) + "))");
    pc.line("(store (ptr unsigned_char) " + eword + " " + pe + ")");
    pc.line("(let " + ps + " int (call int &\"mrbbc_protect\" &\"" + r.fn + "\" " + pd + " " + pe + "))");
    pc.line("(let " + okf + " bool (eq int " + ps + " (const int 1)))");
    pc.line("(if " + okf + " (then (goto " + r.dispatch + ")))");
    if (r.ens) {
      // an ensure's body raised: its error is kept in esave (its exception rooted by eexc) while the clause runs, which is
      // entered past its EXCEPT with R(a) true; no exit is pending (status 0), and the RAISEIF re-raises it
      const std::string sp = pc.fresh();
      pc.line("(let " + sp + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
      pc.line("(store long " + sp + " (const long 0))");
      pc.line("(eval (call void &\"mrbbc_ensure_save\" " + pc.reg(r.ereg) + " $\"eexc_" + r.tag + "\" $\"esave_" + r.tag +
              "\" " + pe + "))");
      // (the clause's code may start with a region of its own: its protect call, before which "p<pc>" is)
      std::string into = lbl(r.fail + r.elen);
      for (const Region *x : regions) {
        if (x->begin == r.fail + r.elen && x->parent == r.parent) into = "\"p" + std::to_string(x->begin) + "\"";
      }
      pc.line("(goto " + into + ")");
      return;
    }
    pc.line("(goto " + lbl(r.fail) + ")");
  };

  // A RETURN (or RETURN_BLK in a method). In a region it leaves the region's function with its status set (the dispatch
  // takes it). In the ensure clause it is the clause's own return, which clears retpend, unless it is the trailing RETURN,
  // which keeps the value already in ret when a return out of the body is pending. Elsewhere it is the copy.
  auto emit_return = [&](Ctx &c, std::size_t pc, const std::string &val) {
    if (!ensure || &c != &hc) {
      emit_pops(c, pops(pc, SIZE_MAX));
      c.line("(copy " + vsize() + " %0 " + val + ")");
      c.line("(return)");
      return;
    }
    if (pc >= rt && pc < ens) {
      throw Refused("refused: a return in a rescue clause outside its body is not lowered yet (pc " + std::to_string(pc) + ")");
    }
    const std::string rp = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    if (kind == Kind::Block) {
      // a return in a block's ensure clause overrides the pending exit, which is not held any more
      c.line("(store long " + rp + " (const long 0))");
    } else if (ensure_end != 0 && pc == ensure_end) {
      const std::string v = c.fresh(), pend = c.fresh();
      c.line("(let " + v + " long (load long " + rp + "))");
      c.line("(let " + pend + " bool (eq long " + v + " (const long 1)))");
      c.line("(if " + pend + " (then (return)))");
    } else {
      c.line("(store long " + rp + " (const long 0))");
    }
    emit_pops(c, pops(pc, SIZE_MAX));
    c.line("(copy " + vsize() + " %0 " + val + ")");
    c.line("(return)");
  };
  // After an ensure's RAISEIF, a pending return (1) leaves with the
  // value already in ret; a held return or break (2, 3) is put back (mrbbc_unwind_release) and leaves.
  auto emit_pending_exit = [&](Ctx &c) {
    const std::string rp = c.fresh(), v = c.fresh(), p1 = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    c.line("(let " + v + " long (load long " + rp + "))");
    c.line("(let " + p1 + " bool (eq long " + v + " (const long 1)))");
    c.line("(if " + p1 + " (then (return)))");
    for (long k : {2L, 3L}) {
      const std::string hit = c.fresh();
      c.line("(let " + hit + " bool (eq long " + v + " (const long " + std::to_string(k) + ")))");
      c.line("(if " + hit + " (then (eval (call void &\"mrbbc_unwind_release\" (const long " + std::to_string(k) +
             ") $\"retval\" $\"rethome\"))");
      c.line("  (return)))");
    }
  };
  // the held jumps of pend_targets, taken at the ensure clause's exit (pend_leave): a jump whose retpend is target + 2 goes there
  // The label of pc in the host's function: its own code, the entry of a region it holds, or an exit through its trampolines
  // (finish_region; the host's dispatch in its parent takes it).
  auto host_go = [&](std::size_t pc) -> std::string {
    const Region *t = region_at(pc);
    if (t == host) return lbl(pc);
    for (const Region *x : regions) {
      if (x->begin == pc && x->parent == host) return "\"p" + std::to_string(pc) + "\"";
    }
    if (t != nullptr && region_inside(t, host)) {
      throw Refused("refused: a jump held by an ensure into a protected region (to pc " + std::to_string(pc) + ")");
    }
    host->exits.insert(pc);
    return "\"x" + std::to_string(pc) + "\"";
  };
  auto pend_leave_check = [&](Ctx &c) {
    const std::string rp = c.fresh(), v = c.fresh();
    c.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
    c.line("(let " + v + " long (load long " + rp + "))");
    // A body that returned (retpend 1) leaves through the trailing RETURN, not the code after the clause: a loop's back edge
    // there would drop the return. When the clause's exit is that RETURN itself (no code between), it checks retpend already.
    if (ensure_end != 0 && pend_leave != ensure_end) {
      const std::string ret = c.fresh();
      c.line("(let " + ret + " bool (eq long " + v + " (const long 1)))");
      // (a RETURN in a region, mixed mode, is the region's: the value is in ret already, and the function returns)
      c.line("(if " + ret + " (then " + (region_at(ensure_end) == host ? "(goto " + lbl(ensure_end) + ")" : std::string("(return)")) + "))");
    }
    for (std::size_t t : pend_targets) {
      const std::string hit = c.fresh();
      c.line("(let " + hit + " bool (eq long " + v + " (const long " + std::to_string(t + 2) + ")))");
      if (host != nullptr) {
        c.line("(if " + hit + " (then (goto " + host_go(t) + ")))");
        continue;
      }
      // a target in the function's code, or the first pc of a region there (mixed mode: before its protect call)
      std::string to = lbl(t);
      if (const Region *tr = region_at(t); tr != nullptr) {
        bool entry = false;
        for (const Region *x : regions) entry = entry || (x->begin == t && x->parent == nullptr);
        if (!entry) throw Refused("refused: a jump held by an ensure into a protected region (to pc " + std::to_string(t) + ")");
        to = "\"p" + std::to_string(t) + "\"";
      }
      c.line("(if " + hit + " (then (goto " + to + ")))");
    }
  };
  // Whether a region of the ensure (or the single rescue) may leave to target: an ensure alone leaves its body only at its end
  // (the normal exit, the fall-out of the clause). The body of a rescue inside an ensure leaves it at its end; the rescue clause
  // leaves it to the ensure clause, to its unmatched RAISEIF, or at its end; the else clause at its end, the ensure clause. A
  // held jump (pend_targets) is an exit too: the dispatch runs the ensure clause first.
  auto base_exit_ok = [&](const Region *b, std::size_t target) {
    bool exit_ok = !ensure || target == re;
    if (two) {
      exit_ok = b == &reg1   ? target == re
                : b == &reg3 ? target == ens
                             : (target == two_pcs.nomatch || target == ens || target == reg2.end);
    }
    return exit_ok || pend_targets.count(target) != 0;
  };
  // the registers that hold a method's block parameter (b.call on them is a yield, see the SEND case)
  const BlockFlow blk_flow = kind == Kind::Method ? block_flow(irep, pr) : BlockFlow{};
  // def_run: the TDEFs after insns[idx] that one table call defines with it (rows has its row): the same a, no jump target,
  // handler boundary, region change or ensure exit at them, and a row each that the per-def path would lower as plainly
  // (no refusal, def_row_fits). Returns the index past the run; def_run_end is the end of the run being skipped.
  std::size_t def_run_end = 0;
  // Whether insns[k], which runs right after a def, sets R[a] without reading it or raising: the def's symbol in R[a] is
  // not read then, and is not stored.
  auto reg_overwritten = [&](std::size_t k, std::uint32_t a) {
    if (k >= insns.size() || insns[k].args.empty() || insns[k].args[0] != a) return false;
    switch (insns[k].op) {
      case mrb::OP_MOVE: return insns[k].args[1] != a;
      case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
      case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
      case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM: case mrb::OP_LOADNIL:
      case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_TDEF:
        return true;
      default:
        return false;
    }
  };
  // R[a] = self (the MOVE or LOADSELF before each SDEF of `def self.name` in a run)
  auto self_copy = [](const mrb::Insn &m, std::uint32_t a) {
    return (m.op == mrb::OP_MOVE && m.args[0] == a && m.args[1] == 0) || (m.op == mrb::OP_LOADSELF && m.args[0] == a);
  };
  std::set<std::size_t> run_stops;
  bool run_stops_made = false;
  auto make_run_stops = [&]() {
    if (!run_stops_made) {
      run_stops_made = true;
      for (const mrb::Insn &j : insns) {
        if (j.op == mrb::OP_JMP || j.op == mrb::OP_JMPUW) run_stops.insert(jump_target(j, s16(j.args[0])));
        else if (is_jump_op(j.op)) run_stops.insert(jump_target(j, s16(j.args[1])));
      }
      for (const mrb::Catch &h : irep.catches) {
        run_stops.insert(h.begin);
        run_stops.insert(h.end);
        run_stops.insert(h.target);
      }
      if (pend_leave != 0) run_stops.insert(pend_leave);
    }
  };
  auto def_run = [&](std::size_t idx, std::vector<DefRow> &rows) {
    if (!def_row_fits(rows[0])) return idx + 1;
    make_run_stops();
    const std::uint32_t a = insns[idx].args[0];
    const Region *first = region_at(insns[idx].pc);
    const bool sdef = insns[idx].op == mrb::OP_SDEF;
    std::size_t j = idx + 1;
    for (; j < insns.size(); j += sdef ? 2 : 1) {
      std::size_t at = j;
      if (sdef) {
        if (j + 1 >= insns.size() || !self_copy(insns[j], a) || run_stops.count(insns[j].pc) != 0 || region_at(insns[j].pc) != first) break;
        at = j + 1;
      }
      const mrb::Insn &d = insns[at];
      if (d.op != insns[idx].op || d.args[0] != a || run_stops.count(d.pc) != 0 || region_at(d.pc) != first) break;
      const std::string name = sym_at(irep, d.args[1], d.pc);
      if (!plain_symbol(name) && !operator_symbol(name)) break;
      const mrb::Irep &body = child_at(irep, d.args[2], d.pc);
      Params bp;
      if (!body_params(body, bp) || !block_param_unread(body, bp, true)) break;
      const DefRow r{name, number_of(sh.method_ids, body, "method"), bp.req + bp.post, bp.rest != 0 ? -1L : bp.len(),
                     static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0)};
      if (!def_row_fits(r)) break;
      rows.push_back(r);
    }
    return j;
  };
  // lit_run: a straight run of literal loads at insns[idx] in a class body or the main program (code run once) as one
  // mrbbc_lit_run call over a byte code of them (lit_code), when it has 4 or more; the same stops as def_run. Returns the
  // index past the run (idx when there is none); lit_run_end is the end of the run being skipped.
  std::size_t lit_run_end = 0;
  auto lit_code = [&](const mrb::Insn &d, std::string &code) {
    if (d.ext != 0) return false;
    const std::vector<std::uint32_t> &y = d.args;
    auto regs_ok = [&](std::uint32_t lo, std::uint32_t n) { return lo < 256 && lo + n <= frame_regs && lo + n <= 256; };
    auto u16 = [&](unsigned v) { code += static_cast<char>(v & 0xff); code += static_cast<char>(v >> 8); };
    auto int_op = [&](long long v) {
      if (v >= -128 && v <= 127) {
        code += static_cast<char>(MRBBC_LIT_I8_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(static_cast<signed char>(v));
      } else if (v >= INT32_MIN && v <= INT32_MAX) {
        code += static_cast<char>(MRBBC_LIT_I32_);
        code += static_cast<char>(y[0]);
        const auto u = static_cast<std::uint32_t>(static_cast<std::int32_t>(v));
        for (int k = 0; k < 4; ++k) code += static_cast<char>((u >> (8 * k)) & 0xff);
      } else {
        return false;
      }
      return true;
    };
    if (y.empty() || !regs_ok(y[0], 1)) return false;
    switch (d.op) {
      case mrb::OP_LOADI8: return int_op(y[1]);
      case mrb::OP_LOADINEG: return int_op(-static_cast<long long>(y[1]));
      case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6: case mrb::OP_LOADI_7:
        return int_op(static_cast<long long>(d.op) - mrb::OP_LOADI_0);
      case mrb::OP_LOADI16: return int_op(s16(y[1]));
      case mrb::OP_LOADI32: return int_op(static_cast<std::int32_t>((y[1] << 16) + y[2]));
      case mrb::OP_LOADL:
        if (y[1] >= irep.pool.size() || irep.pool[y[1]].kind != mrb::Pool::Kind::Int) return false;
        return int_op(irep.pool[y[1]].i);
      case mrb::OP_LOADSYM: {
        const std::string &name = sym_at(irep, y[1], d.pc);
        if (name.find('\0') != std::string::npos) return false;
        const int k = lit_name(sh, symbol_data(sh, name));
        if (k > 0xffff) return false;
        code += static_cast<char>(MRBBC_LIT_SYM_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        return true;
      }
      case mrb::OP_LOADNIL: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
        code += static_cast<char>(d.op == mrb::OP_LOADNIL ? MRBBC_LIT_NIL_ : d.op == mrb::OP_LOADTRUE ? MRBBC_LIT_TRUE_ : MRBBC_LIT_FALSE_);
        code += static_cast<char>(y[0]);
        return true;
      case mrb::OP_STRING: case mrb::OP_FSTRING: {
        if (y[1] >= irep.pool.size() || irep.pool[y[1]].kind != mrb::Pool::Kind::Str || irep.pool[y[1]].s.size() > 0xffff) return false;
        const int k = lit_name(sh, string_data(sh, irep.pool[y[1]].s));
        if (k > 0xffff) return false;
        code += static_cast<char>(d.op == mrb::OP_STRING ? MRBBC_LIT_STR_ : MRBBC_LIT_FSTR_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        u16(static_cast<unsigned>(irep.pool[y[1]].s.size()));
        return true;
      }
      case mrb::OP_MOVE:
        if (!regs_ok(y[1], 1)) return false;
        code += static_cast<char>(MRBBC_LIT_MOVE_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      case mrb::OP_HASH:
        if (!regs_ok(y[0], 2 * y[1] + 1) || y[1] > 255) return false;
        code += static_cast<char>(MRBBC_LIT_HASH_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      case mrb::OP_ARRAY: case mrb::OP_ARRAY2: {
        const std::uint32_t src = d.op == mrb::OP_ARRAY ? y[0] : y[1], n = d.op == mrb::OP_ARRAY ? y[1] : y[2];
        if (!regs_ok(src, n) || n > 255) return false;
        code += static_cast<char>(MRBBC_LIT_ARRAY_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(src);
        code += static_cast<char>(n);
        return true;
      }
      case mrb::OP_SETCONST: {
        // as the SETCONST case lowers it in the main program and in a class body (not a `class << self` one)
        const bool main = kind == Kind::Main;
        if (!main && (kind != Kind::Class || sh.sclass_self.count(&irep) != 0 || sh.sclass_bodies.count(&irep) != 0)) return false;
        const int k = lit_name(sh, symbol_data(sh, sym_at(irep, y[1], d.pc)));
        if (k > 0xffff) return false;
        code += static_cast<char>(main ? MRBBC_LIT_SETCONST_OBJ_ : MRBBC_LIT_SETCONST_);
        code += static_cast<char>(y[0]);
        u16(static_cast<unsigned>(k));
        return true;
      }
      case mrb::OP_ARYPUSH: case mrb::OP_HASHADD:
        if (!regs_ok(y[0], (d.op == mrb::OP_HASHADD ? 2 : 1) * y[1] + 1) || y[1] > 255) return false;
        code += static_cast<char>(d.op == mrb::OP_ARYPUSH ? MRBBC_LIT_ARYPUSH_ : MRBBC_LIT_HASHADD_);
        code += static_cast<char>(y[0]);
        code += static_cast<char>(y[1]);
        return true;
      default:
        return false;
    }
  };
  // register facts (KnownInts and Fused, above lower_irep)
  const std::set<std::size_t> landing = ver_landing(landing_pcs(irep, insns), ver);
  const KnownInts known = known_ints(insns, landing);
  // type facts (type_facts, above lower_irep); a build without mruby-complex has no Complex value
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  const TypeFacts tyf =
      type_facts(irep, insns, no_complex, &ver.facts, sh.spec.seed_irep == &irep ? &sh.spec.seed : nullptr);
  auto ty_of = [&](std::size_t idx, std::uint32_t r) {
    const auto it = tyf[idx].find(r);
    return it == tyf[idx].end() ? static_cast<int>(kTyNone) : it->second;
  };
  const LiveClears live_nil = live_clears(irep, insns, c.heap || !iter_blocks.empty());
  std::size_t fused_pc = SIZE_MAX;  // the JMPIF or JMPNOT that tests fused_var instead of its register
  std::string fused_var;
  const Ctx *fused_ctx = nullptr;
  std::size_t elided_pc = SIZE_MAX;  // a SEND or GETIDX that its ARRAY did already (a literal array that does not escape)
  // a STRING left to the EQ right after it (the comparison of a String with the literal, mrbbc_eq_strlit): the EQ's index
  // and the literal's data item and length
  std::size_t strlit_eq_idx = SIZE_MAX;
  std::string strlit_item;
  std::size_t strlit_len = 0;
  // Unboxed Floats: the temporaries whose Float the operator that wrote them left in a double (Unboxed). float_unbox(idx)
  // tells whether the + - * or / at idx may: its register R is a temporary (no block can see it), and the next instruction
  // that reads R is a Float operator (+ - * / < <= > >=) in the same straight-line code, after which R is written before
  // it is read again. In between and after it, until that write, come only loads, MOVEs, those operators and ADDI/SUBI,
  // none of them reading R, with no jump landing there and no protected region starting there. R keeps its old value until
  // then, so the collector sees a valid value in it.
  std::map<unsigned, Unboxed> unboxed;
  auto float_operator = [](int op) {
    return op == mrb::OP_ADD || op == mrb::OP_SUB || op == mrb::OP_MUL || op == mrb::OP_DIV || op == mrb::OP_LT ||
           op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE;
  };
  auto loads = [](int op) {
    return op == mrb::OP_LOADL || op == mrb::OP_LOADNIL || op == mrb::OP_LOADTRUE || op == mrb::OP_LOADFALSE ||
           op == mrb::OP_LOADSELF || op == mrb::OP_LOADSYM || op == mrb::OP_LOADI__1 || op == mrb::OP_LOADI8 ||
           op == mrb::OP_LOADINEG || op == mrb::OP_LOADI16 || op == mrb::OP_LOADI32 ||
           (op >= mrb::OP_LOADI_0 && op <= mrb::OP_LOADI_7);
  };
  auto plain_pc = [&](std::size_t from, std::size_t pc) {
    if (landing.count(pc) != 0 || region_at(pc) != region_at(from)) return false;
    for (const Region *r : regions) {
      if (r->begin == pc) return false;
    }
    return true;
  };
  // self calls that pass literal arrays as runs of values (vargs_sites)
  VargsSites vsites = vargs_sites(sh, irep, insns, [&](std::size_t from, std::size_t pc) {
    return plain_pc(from, pc) && pc != pend_leave;
  }, kind == Kind::Method);
  vrest_pass_sites(sh, vrest, irep, insns, vsites);  // and the calls that pass a rest parameter on (vrest_pass_site)
  // Liveness of the temporaries, in a function with no catch table: live[i] are the registers some path from insns[i]
  // reads before it writes them. A load writes its register, MOVE reads one and writes one, the operators read their
  // operands and write R[a], the jumps and the returns read their operand; any other instruction reads every register
  // (and writes none), so the sets are never too small. The edges are the fallthroughs, the jumps and ENTER's entries;
  // without a catch table there is no other. (A local may also be read by a block after the return; dead_from asks only
  // of temporaries, which no block sees.)
  std::vector<std::vector<bool>> live;
  // Float locals of a function with one rescue (flt_catch_mode): the same liveness with each protected pc's edge to its
  // handler, which unbox_local asks of a local at the handler
  const bool flt_catch = flt_catch_mode(irep, kind, rescue && !ensure && !two && !nest && !mixed && host == nullptr &&
                                                       regions.size() == 1 && region_at(rt) == nullptr);
  // (a Float returned from the protected region: the operator at its end, and the region's own request)
  const std::size_t flt_rret = flt_catch && kind == Kind::Method && !oc.fret.empty() ? flt_ret_region(irep, insns) : SIZE_MAX;
  const std::string flt_rfret = flt_rret != SIZE_MAX ? flt_region_take(*regions[0]->ctx) : std::string();
  if ((irep.catches.empty() || flt_catch) && flt_inline()) {
    const std::size_t n = insns.size();
    const std::size_t nr = std::max<std::size_t>(irep.nregs, 1) + kRegSlack;
    std::map<std::size_t, std::size_t> at;
    for (std::size_t i = 0; i < n; ++i) at[insns[i].pc] = i;
    std::vector<std::vector<std::size_t>> succ(n);
    for (std::size_t i = 0; i < n; ++i) {
      const mrb::Insn &in = insns[i];
      auto edge = [&](std::size_t pc) {
        const auto it = at.find(pc);
        if (it != at.end()) succ[i].push_back(it->second);
      };
      if (in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL ||
          in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE || in.op == mrb::OP_BREAK || in.op == mrb::OP_STOP)
        continue;
      if (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) {
        edge(jump_target(in, s16(in.args.at(0))));
        continue;
      }
      if (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL) {
        edge(jump_target(in, s16(in.args.at(1))));
      }
      if (in.op == mrb::OP_ENTER) {
        for (std::size_t j = i + 1; j < n; ++j) {
          edge(insns[j].pc);
          if (insns[j].op != mrb::OP_JMP) break;
        }
      }
      for (const mrb::Catch &h : flt_catch ? irep.catches : std::vector<mrb::Catch>()) {
        if (in.pc >= h.begin && in.pc < h.end) edge(h.target);  // (a raise goes to the handler)
      }
      if (i + 1 < n) succ[i].push_back(i + 1);
    }
    live.assign(n, std::vector<bool>(nr, false));
    for (bool more = true; more;) {
      more = false;
      for (std::size_t k = n; k-- > 0;) {
        const mrb::Insn &in = insns[k];
        std::vector<bool> l(nr, false);
        for (std::size_t s2 : succ[k]) {
          for (std::size_t r = 0; r < nr; ++r) l[r] = l[r] || live[s2][r];
        }
        const unsigned a = in.args.empty() ? 0 : in.args[0];
        auto def = [&](unsigned r) { if (r < nr) l[r] = false; };
        auto use = [&](unsigned r) { if (r < nr) l[r] = true; };
        if (ext_prefix(in) || in.op == mrb::OP_NOP || in.op == mrb::OP_JMP) {
        } else if (loads(in.op)) {
          def(a);
        } else if (in.op == mrb::OP_MOVE) {
          def(a);
          use(in.args.at(1));
        } else if (float_operator(in.op) || in.op == mrb::OP_EQ) {
          use(a);
          use(a + 1);
        } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV ||
                   in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL ||
                   in.op == mrb::OP_RETURN || in.op == mrb::OP_RETURN_BLK || in.op == mrb::OP_BREAK) {
          use(a);
        } else if (in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE ||
                   in.op == mrb::OP_RETFALSE || in.op == mrb::OP_STOP) {
        } else if (flt_window_op(in)) {
          const RegUse u = flt_reg_use(in);
          for (unsigned r : u.def) def(r);
          for (unsigned r : u.use) use(r);
        } else if (flt_catch && flt_catch_use(in, def, use)) {
        } else {
          l.assign(nr, true);
        }
        if (l != live[k]) {
          live[k] = std::move(l);
          more = true;
        }
      }
    }
  }
  // R is written before it is read, from the instruction at j on
  auto dead_from = [&](std::size_t from, std::size_t j, unsigned R) {
    if (!live.empty()) return j >= insns.size() || (R < live[j].size() && !live[j][R]);
    for (; j < insns.size(); ++j) {
      const mrb::Insn &in = insns[j];
      if (!plain_pc(from, in.pc) || ext_prefix(in)) return false;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (float_operator(in.op) || in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
        if (a == R || (float_operator(in.op) && a + 1 == R)) return false;
      } else if (in.op == mrb::OP_MOVE) {
        if (in.args.at(1) == R) return false;
        if (a == R) return true;
      } else if (loads(in.op)) {
        if (a == R) return true;
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, R)) return false;
        if (reg_in(u.def, R)) return true;
      } else {
        return false;
      }
    }
    return false;
  };
  // Unboxed Float locals (the JIT's unboxed doubles kept across a loop's back edge, MMC's mrb_float2 locals): a local L of
  // a function with no catch table, which no block reads or sets (no GETUPVAR or SETUPVAR of it in a nested irep), may
  // keep its Float in a double dL with a bool fL that says it is there (a function-wide pair, made before the first
  // instruction, so the flag is right on every path whatever the joins). While fL is set, L's slot keeps an older value,
  // which the collector may still see. The pair is set by a MOVE into L of an operator's unboxed result (float_unbox: the
  // MOVE is that result's reader) or of another such local, and copied by a MOVE of L into a temporary whose reader is a
  // Float operator (move_unbox: the temporary is unboxed for it, as an operator's result is). Every other instruction that
  // may read L boxes it into its slot first (materialize): any instruction but the loads, MOVE, NOP, JMP and the Float and
  // integer operators boxes them all, and those box the locals they read. A load or another MOVE into L clears fL.
  const bool local_unbox = flt_inline() && (irep.catches.empty() || flt_catch) && kind != Kind::Class;
  std::set<std::uint32_t> upvar_regs;  // the registers a nested irep reads or sets
  if (local_unbox) {
    std::function<void(const mrb::Irep &)> scan = [&](const mrb::Irep &ir) {
      for (const mrb::Irep &child : ir.reps) {
        for (const mrb::Insn &in : mrb::decode_iseq(child)) {
          if (in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) upvar_regs.insert(in.args.at(1));
        }
        scan(child);
      }
    };
    scan(irep);
  }
  // (flt_catch_mode: L is dead where each handler starts)
  auto flt_catch_dead = [&](std::uint32_t L) {
    for (const mrb::Catch &h : irep.catches) {
      for (std::size_t i = 0; i < insns.size(); ++i) {
        if (insns[i].pc == h.target && (live.empty() || L >= live[i].size() || live[i][L])) return false;
      }
    }
    return !live.empty();
  };
  auto unbox_local = [&](std::uint32_t L) {
    return local_unbox && L >= 1 && L < irep.nlocals && upvar_regs.count(L) == 0 && (!flt_catch || flt_catch_dead(L));
  };
  // Floats across calls (docs/notes/mrbbc-pathb.md): a GETIV into a temporary whose reader is a Float operator takes the
  // double of an instance variable that holds one unboxed (emit_getiv's give); a SETIV of an operator's unboxed result keeps
  // the double in the node (mrbbc_setiv_flt); and the new of a class with a simple initializer (esc_new_fast) of
  // arguments some of which an operator left unboxed tries the simple new with those doubles first (fnew_site,
  // emit_fnew_fast), and boxes them for the call's other paths.
  auto fnew_site = [&](std::size_t j) {
    const mrb::Insn &in = insns[j];
    if (in.op != mrb::OP_SEND || !flt_inline() || in.args.at(1) >= irep.syms.size()) return false;
    const unsigned n = in.args.at(2) & 0x0f, k = in.args.at(2) >> 4;
    return n >= 1 && n <= 8 && k == 0 && sym_at(irep, in.args.at(1), in.pc) == "new" && sh.methods_named.count("new") == 0 &&
           sh.defined.count("new") == 0 && sh.struct_sites.count({&irep, in.pc}) == 0 && esc_has_sinit(sh, n) &&
           in.pc != pend_leave;
  };
  // Float items of Arrays (docs/notes/mrbbc-pathb.md): the SETIDX at k may store an operator's unboxed result R[a+2] as an
  // unboxed item (emit_ary_set_flt) when the inline path runs (ary_index_inline, no []= of the program) and neither R[a+2] nor
  // R[a] (where SETIDX leaves its value) is read after it before it is written; fset_move: the MOVE at j copies an operator's
  // result into a temporary T that only such a SETIDX reads next, as `w[j] += x` does, across instructions that neither read
  // nor write T. Only an operator's result: it has no box, so the item's box, made when a read needs a value, is its only
  // one (a local's Float may have one already).
  auto fset_at = [&](std::size_t k) {
    const mrb::Insn &in = insns[k];
    if (in.op != mrb::OP_SETIDX || !flt_inline() || !ary_index_inline() || sh.defined.count("[]=") != 0 ||
        sh.native_names.count("[]=") != 0)
      return false;
    const unsigned a = in.args.at(0);
    return a >= irep.nlocals && dead_from(in.pc, k + 1, a) && dead_from(in.pc, k + 1, a + 2);
  };
  auto fset_move = [&](std::size_t j) {
    const mrb::Insn &mv = insns[j];
    if (mv.op != mrb::OP_MOVE || mv.args.at(0) < irep.nlocals || mv.args.at(0) == mv.args.at(1)) return false;
    const unsigned T = mv.args.at(0);
    for (std::size_t k = j + 1; k < insns.size(); ++k) {
      const mrb::Insn &in = insns[k];
      if (!plain_pc(mv.pc, in.pc) || ext_prefix(in)) return false;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (in.op == mrb::OP_SETIDX && a + 2 == T) return fset_at(k);
      if (in.op == mrb::OP_MOVE) {
        if (a == T || in.args.at(1) == T) return false;
      } else if (loads(in.op)) {
        if (a == T) return false;
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, T) || reg_in(u.def, T)) return false;
      } else {
        return false;
      }
    }
    return false;
  };
  // The index of the instruction after insns[idx] that reads its register R (the operator's result, or the temporary a MOVE
  // wrote), when that reader may take R unboxed: a Float operator in the same straight-line code, after which R is written
  // before it is read again, or (to_local) a MOVE of R into a local that unbox_local allows, with the same condition after
  // it. SIZE_MAX otherwise.
  // Wider Float returns (flt_ret_wide): a JMP to a RETURN of a temporary, and the fallthrough into such a RETURN that a jump
  // lands on, are the return itself (fret_fold) where an unboxed value reaches them
  const FretFold fret_fold(insns, irep, landing, kind == Kind::Method && !oc.fret.empty());
  // A RETURN of R[r - 1] folded into a jump or a fallthrough (FretFold): given when the value is unboxed there
  auto fret_fold_emit = [&](Ctx &c, unsigned r) {
    if (r == 0 || &c != &oc) return false;
    const auto u = unboxed.find(r - 1);
    if (u == unboxed.end()) return false;
    emit_fret_give(c, oc.fret, c.reg(r - 1), u->second);
    unboxed.erase(u);
    emit_return(c, SIZE_MAX, c.reg(r - 1));
    return true;
  };
  auto unboxed_reader = [&](std::size_t idx, unsigned R, bool to_local, bool ops_only = false) -> std::size_t {
    const mrb::Insn &p = insns[idx];
    const bool fset_prod = !ops_only && (p.op == mrb::OP_ADD || p.op == mrb::OP_SUB || p.op == mrb::OP_MUL ||
                                         p.op == mrb::OP_DIV);  // (Float items of Arrays: fset_at)
    for (std::size_t j = idx + 1; j < insns.size(); ++j) {
      const mrb::Insn &in = insns[j];
      if (!ops_only && fret_fold.fall(j, oc.esc) == R + 1) return j;  // (flt_ret_wide)
      if (!ops_only && idx == flt_rret && j == idx + 1 && p.args.at(0) == R) return j;  // (flt_ret_region)
      if (!plain_pc(p.pc, in.pc) || ext_prefix(in)) return SIZE_MAX;
      const unsigned a = in.args.empty() ? 0 : in.args[0];
      if (float_operator(in.op)) {
        if (a == R) return j;                       // the reader writes R too
        if (a + 1 == R) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI) {
        if (a == R) return SIZE_MAX;
      } else if (in.op == mrb::OP_MOVE) {
        if (to_local && in.args.at(1) == R && a != R && unbox_local(a)) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
        if (fset_prod && in.args.at(1) == R && fset_move(j)) return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
        if (a == R || in.args.at(1) == R) return SIZE_MAX;
      } else if (loads(in.op)) {
        if (a == R) return SIZE_MAX;
      } else if (in.op == mrb::OP_SETIV && a == R && !g_no_ic && !ops_only) {
        return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;  // (Floats across calls)
      } else if (fset_prod && in.op == mrb::OP_SETIDX && a + 2 == R && fset_at(j)) {
        return j;  // (Float items of Arrays)
      } else if (!ops_only && fnew_site(j) && R > a && R <= a + (in.args.at(2) & 0x0f)) {
        return dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (!ops_only && in.op == mrb::OP_SETUPVAR && a == R && kind == Kind::Block &&
                 !pvf_frame(sh, irep, in).empty()) {  // (Float upvars: pvf_set)
        const bool ret = j + 1 < insns.size() && insns[j + 1].op == mrb::OP_RETURN && insns[j + 1].args.at(0) == R &&
                         plain_pc(p.pc, insns[j + 1].pc);
        return ret || dead_from(p.pc, j + 1, R) ? j : SIZE_MAX;
      } else if (flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        if (reg_in(u.use, R) || reg_in(u.def, R)) return SIZE_MAX;
      } else if (in.op == mrb::OP_RETURN && !oc.fret.empty() && a == R && !ops_only && region_at(in.pc) == nullptr) {
        return j;  // a method that gives its Float unboxed when asked (flt_ret)
      } else if (!ops_only && fret_fold.jump(j, oc.esc) == R + 1) {
        return j;  // (flt_ret_wide)
      } else {
        return SIZE_MAX;
      }
    }
    return SIZE_MAX;
  };
  auto float_unbox = [&](std::size_t idx) {
    const unsigned R = insns[idx].args.at(0);
    if (!flt_inline() || R < irep.nlocals) return false;
    return unboxed_reader(idx, R, true) != SIZE_MAX;
  };
  // Floats returned unboxed (flt_ret): a call without a block of a name some body of which may give its Float unboxed,
  // whose value (a temporary) a Float operator reads as an operator's result would be read (float_unbox)
  // (kFretMeth: a body of the name may give its Float, which any of these readers takes; kFretAcc: an attr_reader of the name
  // gives the double of an instance variable, only to a Float operator, so that the variable's own box, made when another
  // read needs a value, is the only box of that Float, as mruby's Floats are the same object when they are equal)
  constexpr int kFretMeth = 1, kFretAcc = 2;
  auto fret_site = [&](std::size_t idx) -> int {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SEND && in.op != mrb::OP_SSEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SSEND0) return 0;
    if (!flt_inline() || in.args.at(0) < irep.nlocals || in.args.at(1) >= irep.syms.size()) return 0;
    const auto named = sh.methods_named.find(sym_at(irep, in.args.at(1), in.pc));
    if (named == sh.methods_named.end() || named->first == "initialize") return 0;
    bool meth = false, acc = false;
    for (int m : named->second) {
      const auto a = sh.accessors.find(m);
      meth = meth || fret_target(sh, m);
      acc = acc || fret_reader(sh, m);  // (Float readers)
      acc = acc || (a != sh.accessors.end() && !a->second.second && !g_no_ic);
    }
    int out = 0;
    if (meth && unboxed_reader(idx, in.args.at(0), true) != SIZE_MAX) out |= kFretMeth;
    if (acc && unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX) out |= kFretAcc;
    return out;
  };
  auto getiv_site = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return in.op == mrb::OP_GETIV && flt_inline() && !g_no_ic && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX;
  };
  // Float items of Arrays: a GETIDX or GETIDX0 into a temporary whose reader is a Float operator takes the double of an
  // unboxed item (emit_ary_fitem's give), only to such an operator, as for an instance variable
  auto fidx_site = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return (in.op == mrb::OP_GETIDX || in.op == mrb::OP_GETIDX0) && sh.fitems && flt_inline() && ary_index_inline() &&
           sh.defined.count("[]") == 0 && sh.native_names.count("[]") == 0 && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false, true) != SIZE_MAX;
  };
  // the locals that may hold an unboxed Float (the MOVEs into them that carry one), each with its double and its flag
  std::set<std::uint32_t> flt_locals;
  for (std::size_t i = 0; local_unbox && i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    const bool arith = in.op == mrb::OP_ADD || in.op == mrb::OP_SUB || in.op == mrb::OP_MUL || in.op == mrb::OP_DIV;
    if (arith ? !float_unbox(i) : (fret_site(i) & kFretMeth) == 0) continue;
    const std::size_t j = unboxed_reader(i, in.args.at(0), true);
    if (insns[j].op == mrb::OP_MOVE && unbox_local(insns[j].args.at(0))) flt_locals.insert(insns[j].args.at(0));
  }
  const bool fpin = kind == Kind::Block && flt_blk(sh, irep).fpin;  // (Float block results: inject's accumulator in R1)
  if (fpin && !unbox_local(1)) throw std::runtime_error("internal: the accumulator of " + fname + " is not an unboxed local");
  if (fpin) flt_locals.insert(1);
  for (bool more = !flt_locals.empty(); more;) {
    more = false;
    for (const mrb::Insn &in : insns) {
      if (in.op == mrb::OP_MOVE && flt_locals.count(in.args.at(1)) != 0 && unbox_local(in.args.at(0)) &&
          flt_locals.insert(in.args.at(0)).second)
        more = true;
    }
  }
  // (made at the very start of the body, before anything that may jump into it)
  std::map<std::uint32_t, Unboxed> flt_local;
  std::string pairs;
  for (std::uint32_t L : flt_locals) {
    const Unboxed u{oc.fresh(), oc.fresh()};
    pairs += "  (let " + u.d + " double (i2f double (const " + wty() + " 0)))\n";
    pairs += "  (let " + u.flag + " bool (const bool 0))\n";
    flt_local[L] = u;
  }
  if (fpin) pairs += flt_fpin_take(oc, flt_local.at(1));
  if (!pairs.empty()) {
    const std::string prologue = oc.body.str();
    oc.body.str(std::string());
    oc.body << pairs << prologue;
  }
  // (flt_catch_mode: each function, the region's too, has its own pairs; flt_local is the pairs of the code being lowered)
  std::map<const Ctx *, std::map<std::uint32_t, Unboxed>> flt_ctx_pairs;
  if (flt_catch && !flt_local.empty()) flt_ctx_pairs = flt_catch_pairs(oc, regions, flt_local);
  auto flt_switch = [&](const Ctx &x) {
    if (const auto it = flt_ctx_pairs.find(&x); it != flt_ctx_pairs.end()) flt_local = it->second;
  };
  // Objects that do not escape (esc_plan): the flags and the epoch, at the very start too
  EscPlan esc = esc_plan(sh, irep, oc);
  if (!esc.prologue.empty()) {
    const std::string prologue = oc.body.str();
    oc.body.str(std::string());
    oc.body << esc.prologue << prologue;
    oc.esc = &esc;
  }
  StkPlan stk = stk_plan(sh, irep, oc);  // Objects kept on the stack (stk_plan)
  if (!stk.prologue.empty() || !stk.news.empty() || !stk.sites.empty() || !stk.pre.empty() || !stk.srets.empty()) {
    const std::string prologue = oc.body.str();
    oc.body.str(std::string());
    oc.body << stk.prologue << prologue;
    oc.stk = &stk;
  }
  // a MOVE of an unboxed local into a temporary that a Float operator reads (unboxed_reader)
  auto move_unbox = [&](std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    return in.op == mrb::OP_MOVE && flt_local.count(in.args.at(1)) != 0 && in.args.at(0) >= irep.nlocals &&
           unboxed_reader(idx, in.args.at(0), false) != SIZE_MAX;
  };
  const std::map<std::uint32_t, std::vector<std::uint32_t>> flt_partners = flt_local_partners(insns, flt_local);
  // boxes the Float of a local whose flag is set into its slot
  auto materialize = [&](Ctx &c, std::uint32_t L) {
    const auto it = flt_local.find(L);
    if (it == flt_local.end()) return;
    c.line("(if " + it->second.flag + " (then " + flt_local_box(c, L, it->second.d, flt_partners) + " (set " +
           it->second.flag + " (const bool 0))");
    flt_local_share(c, L, it->second.d, flt_partners, flt_local);
    c.line("))");
  };
  // (flt_catch_mode) a protect call, or a region's exit, boxes the locals of the function it is in
  // (only the locals live at the pc it goes on at: the region's first, or an exit's target)
  auto flt_region_edge = [&](Ctx &x, std::size_t to) {
    if (flt_ctx_pairs.empty()) return;
    flt_switch(x);
    std::size_t k = 0;
    while (k < insns.size() && insns[k].pc != to) ++k;
    for (const auto &e : flt_local) {
      if (k >= insns.size() || live.empty() || e.first >= live[k].size() || live[k][e.first]) materialize(x, e.first);
    }
  };
  // Float upvars of blocks (pvf_all): this body's pvf locals, whose slot may hold a private box
  const std::set<std::uint32_t> *pvf_own = nullptr;
  if (const auto &pa = pvf_all(sh); pa.find(&irep) != pa.end()) pvf_own = &pa.at(&irep);
  // (the SETUPVAR whose register the RETURN right after it gives: its index, the slot's address and the double)
  std::size_t pvf_pend = SIZE_MAX;
  std::string pvf_pend_slot;
  std::size_t pvf_held_until = SIZE_MAX;  // (the Float operator that reads a GETUPVAR's private box: Ctx::pvf_held)
  // a GETUPVAR or SETUPVAR of a pvf local: true when lowered here
  auto pvf_upvar = [&](Ctx &x, std::size_t idx) {
    const mrb::Insn &in = insns[idx];
    const std::string fr = kind == Kind::Block ? pvf_frame(sh, irep, in) : std::string();
    if (fr.empty()) return false;
    const unsigned R = in.args.at(0);
    const std::string p = x.fresh();
    x.line("(let " + p + " (ptr unsigned_char) (offset " + fr + " " + num(kV() * static_cast<long long>(in.args.at(1))) + "))");
    if (in.op == mrb::OP_GETUPVAR) {
      unboxed.erase(R);
      x.line("(copy " + vsize() + " " + x.reg(R) + " " + p + ")");
      const std::size_t j = unboxed_reader(idx, R, false, true);
      if (j != SIZE_MAX) {  // a Float operator reads it: the box stays private unless an operator takes its slow path
        x.pvf_held = x.reg(R);
        pvf_held_until = j;
      } else {
        x.line("(eval (call void &\"mrbbc_pvf_expose\" " + x.reg(R) + "))");
      }
      return true;
    }
    const auto u = unboxed.find(R);
    if (u == unboxed.end()) {
      x.line("(copy " + vsize() + " " + p + " " + x.reg(R) + ")");
      return true;
    }
    x.line("(if " + u->second.flag + " (then");
    pvf_set(x, p, u->second.d);
    x.line(") (else " + pvf_word_copy(x, p, x.reg(R)) + "))");
    if (idx + 1 < insns.size() && insns[idx + 1].op == mrb::OP_RETURN && insns[idx + 1].args.at(0) == R) {
      pvf_pend = idx + 1;
      pvf_pend_slot = p;
    } else {
      unboxed.erase(u);
    }
    return true;
  };
  // the RETURN right after such a SETUPVAR: asked (c.fret, a loop of flt_blk), the double; for a caller that drops the value
  // (the word 8 in the ret slot, pvf_drops), nothing (the register's older value is returned); else the slot's box, which
  // the value exposes
  auto pvf_return = [&](Ctx &x, std::size_t idx) {
    if (idx != pvf_pend) return;
    pvf_pend = SIZE_MAX;
    const unsigned R = insns[idx].args.at(0);
    const auto u = unboxed.find(R);
    if (u == unboxed.end()) return;
    const std::string drop = x.fresh(), dw = load_word(x, "%0");
    x.line("(let " + drop + " bool (eq " + wty() + " " + dw + " " + wconst(8) + "))");
    std::string own = "(if " + drop + " (then) (else " + pvf_word_copy(x, x.reg(R), pvf_pend_slot) +
                      " (eval (call void &\"mrbbc_pvf_expose\" " + x.reg(R) + "))))";
    if (!x.fret.empty() && &x == &oc) {
      const std::string asked = x.fresh();
      x.line("(let " + asked + " bool (ne long " + x.fret + " (const long 0)))");
      own = "(if " + asked + " (then (eval (call void &\"mrbbc_fret_give\" " + u->second.d + "))) (else " + own + "))";
    }
    x.line("(if " + u->second.flag + " (then " + own + "))");
    unboxed.erase(u);
  };
  // the body's own reads of its pvf locals copy the value out: each makes the box an ordinary Float first
  auto pvf_expose_reads = [&](Ctx &x, const mrb::Insn &in, const std::set<std::uint32_t> &own) {
    if (ext_prefix(in)) return;
    const RegUse u = reg_use(in);
    for (std::uint32_t L : own) {
      if (u.all || reg_in(u.use, L)) x.line("(eval (call void &\"mrbbc_pvf_expose\" " + x.reg(L) + "))");
    }
  };
  // Literal arrays that do not escape (AryFuse): the ARRAY or ARRAY2 at idx (n > 0 values into R[a]) whose only use is
  //  - send: a blockless zero-argument min, max, sum, first, last, size, length or empty? of R[a] right after it, which
  //    writes R[a], when the program, its gems and its native methods define no method of that name: the call is the
  //    builtin's, which runs no program code and keeps no reference to the array;
  //  - near: a GETIDX of R[a] after one instruction that sets the index R[a+1]: a LOADI of a small integer (konst, k) or a
  //    MOVE from another register than R[a];
  //  - far: a GETIDX of R[a] (at insns[at]) after up to 16 instructions that neither read nor write R[a] (R[a] a temporary,
  //    which no block sees): moves, loads, arithmetic, blockless sends, GETIDX and ARRAY on registers above R[a].
  // GETIDX of an Array runs no program code (mrbbc_getidx). In every case the call or the GETIDX is at a plain pc (no jump
  // lands there, no protected region starts there, not the ensure clause's exit).
  struct AryFuse {
    enum Kind { kNone, kSend, kNear, kFar } kind = kNone;
    std::string name;     // send: the method
    std::size_t at = 0;   // the index of the SEND or GETIDX
    bool konst = false;   // near: a constant index k
    long long k = 0;
  };
  auto ary_fuse = [&](std::size_t idx) {
    AryFuse f;
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_ARRAY && in.op != mrb::OP_ARRAY2) return f;
    const unsigned a = in.args.at(0), n = in.op == mrb::OP_ARRAY ? in.args.at(1) : in.args.at(2);
    if (n == 0 || idx + 1 >= insns.size()) return f;
    auto plain = [&](const mrb::Insn &m) { return plain_pc(in.pc, m.pc) && m.pc != pend_leave && !ext_prefix(m); };
    const mrb::Insn &nx = insns[idx + 1];
    if ((nx.op == mrb::OP_SEND0 || (nx.op == mrb::OP_SEND && nx.args.at(2) == 0)) && nx.args.at(0) == a && plain(nx)) {
      static const std::set<std::string> fused = {"min", "max", "sum", "first", "last", "size", "length", "empty?"};
      const std::string name = sym_at(irep, nx.args.at(1), nx.pc);
      if (fused.count(name) != 0 && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
          (!sh.gems || sh.gems->tokens(name).empty())) {
        f.kind = AryFuse::kSend;
        f.name = name;
        f.at = idx + 1;
      }
      return f;
    }
    if (idx + 2 < insns.size() && plain(nx)) {
      const mrb::Insn &gx = insns[idx + 2];
      long long k = 0;
      const bool konst = loadi_value(nx, k) && nx.args.at(0) == a + 1;
      const bool moved = nx.op == mrb::OP_MOVE && nx.args.at(0) == a + 1 && nx.args.at(1) != a;
      if ((konst || moved) && gx.op == mrb::OP_GETIDX && gx.args.at(0) == a && plain(gx)) {
        f.kind = AryFuse::kNear;
        f.at = idx + 2;
        f.konst = konst;
        f.k = k;
        return f;
      }
    }
    if (a < irep.nlocals) return f;
    for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 17; ++j) {
      const mrb::Insn &m = insns[j];
      if (!plain(m) || m.args.empty()) return f;
      const unsigned u = m.args[0];
      if (m.op == mrb::OP_GETIDX && u == a) {
        if (j > idx + 1) {
          f.kind = AryFuse::kFar;
          f.at = j;
        }
        return f;
      }
      bool ok = false;
      switch (m.op) {
        case mrb::OP_MOVE: ok = u != a && m.args.at(1) != a; break;
        case mrb::OP_ADDI: case mrb::OP_SUBI: ok = u != a; break;
        case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_EQ: case mrb::OP_LT:
        case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE:
          ok = u != a && u + 1 != a;
          break;
        case mrb::OP_SEND0: case mrb::OP_SEND: case mrb::OP_SSEND0: case mrb::OP_SSEND: case mrb::OP_GETIDX: ok = u > a; break;
        case mrb::OP_ARRAY: ok = u > a; break;
        case mrb::OP_ARRAY2: ok = u > a && m.args.at(1) > a; break;
        default: ok = loads(m.op) && u != a; break;
      }
      if (!ok) return f;
    }
    return f;
  };
  std::map<std::size_t, std::pair<std::string, unsigned>> far_getidx;  // a far GETIDX's pc -> the slot of its items, n
  // A self call at idx whose value is only destructured right after into n >= 2 values (multi_ret): the AREFs of R[a] for
  // 0 .. n-1 at plain pcs, none writing R[a] .. R[a+n-1] (temporaries), which are then written before they are read in the
  // straight-line code after them (moves, loads, sends above them). Returns n (0 for none) and in ids the numbers of the
  // methods of the name whose bodies give n values.
  auto mret_site = [&](std::size_t idx, const std::string &name, std::set<int> &ids) -> unsigned {
    const mrb::Insn &in = insns[idx];
    if (in.op != mrb::OP_SSEND || (in.args.at(2) >> 4) != 0) return 0;
    const unsigned a = in.args.at(0);
    if (a < irep.nlocals) return 0;
    unsigned nv = 0;
    std::size_t j = idx + 1;
    for (; j < insns.size() && insns[j].op == mrb::OP_AREF && insns[j].args.at(1) == a && insns[j].args.at(2) == nv; ++j) {
      if (!plain_pc(in.pc, insns[j].pc) || insns[j].pc == pend_leave) return 0;
      ++nv;
    }
    if (nv < 2 || a + nv > frame_regs) return 0;
    for (std::size_t q = idx + 1; q < j; ++q) {
      if (insns[q].args.at(0) < a + nv && insns[q].args.at(0) >= a) return 0;
    }
    std::set<unsigned> live;
    for (unsigned r = a; r < a + nv; ++r) live.insert(r);
    for (; j < insns.size() && !live.empty(); ++j) {
      const mrb::Insn &m = insns[j];
      if (!plain_pc(in.pc, m.pc) || ext_prefix(m) || m.args.empty()) return 0;
      const unsigned u = m.args[0];
      if (m.op == mrb::OP_MOVE) {
        if (live.count(m.args.at(1)) != 0) return 0;
      } else if (m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 || m.op == mrb::OP_SSEND || m.op == mrb::OP_SSEND0) {
        const bool has_c = m.op == mrb::OP_SEND || m.op == mrb::OP_SSEND;
        const unsigned na = has_c ? (m.args.at(2) & 0x0f) : 0, nk = has_c ? (m.args.at(2) >> 4) : 0;
        const unsigned lo = m.op == mrb::OP_SEND || m.op == mrb::OP_SEND0 ? u : u + 1;
        const unsigned hi = u + (na == 15 ? 1 : na) + (nk == 15 ? 1 : 2 * nk) + 1;
        for (unsigned r : live) {
          if (r >= lo && r <= hi) return 0;
        }
      } else if (!loads(m.op)) {
        return 0;
      }
      live.erase(u);
    }
    if (!live.empty()) return 0;
    auto named = sh.methods_named.find(name);
    if (named == sh.methods_named.end()) return 0;
    for (int m : named->second) {
      if (m < g_method_base || m >= method_end(sh) || method_body(sh, m) == nullptr) continue;
      if (sh.accessors.count(m) != 0 || sh.pruned.count(method_body(sh, m)) != 0) continue;
      if (multi_ret(sh, *method_body(sh, m)) == nv) ids.insert(m);
    }
    return ids.empty() ? 0 : nv;
  };
  std::map<std::size_t, unsigned> mret_arefs;  // an AREF of a multi_ret site's value -> its register (R[a+k])
  // a forwarding call of a rest parameter that is not made (vrest_plan): lowered with the count, then checked
  // (vrest_send_ok); when its lowering read the splat another way, it is lowered again after making the Array
  std::size_t vr_site = SIZE_MAX, vr_slots = 0;
  std::string::size_type vr_pos = 0;
  std::set<std::size_t> vr_failed;
  auto vrest_step = [&](std::size_t idx) {
    if (vr_site != SIZE_MAX) {
      const std::string text = oc.body.str();
      const bool ok = vrest_send_ok(oc, text.substr(vr_pos), vrest.splat_send.at(insns[vr_site].pc));
      oc.vrest_x = 0;
      const std::size_t site = vr_site;
      vr_site = SIZE_MAX;
      if (!ok) {
        oc.body.str(text.substr(0, vr_pos));
        oc.body.seekp(0, std::ios_base::end);
        oc.slots.resize(vr_slots);
        vr_failed.insert(insns[site].pc);
        idx = site;
      }
    }
    if (idx < insns.size() && vrest.splat_send.count(insns[idx].pc) != 0 && vr_failed.count(insns[idx].pc) == 0) {
      vr_site = idx;
      vr_pos = oc.body.str().size();
      vr_slots = oc.slots.size();
      oc.vrest_x = vrest.splat_send.at(insns[idx].pc);
      oc.vrest_used = false;
    }
    return idx;
  };
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    if (vrest.on) idx = vrest_step(idx);
    const mrb::Insn &in = insns[idx];
    const auto &blk_holds = block_registers(blk_flow, in.pc).must;
    sh.unknown_const_recv = unknown_const_recv(sh, irep, insns, idx) ? in.pc : SIZE_MAX;
    sh.host_const_recv = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0 || in.op == mrb::OP_SENDB)
                             ? host_const_name(sh, irep, insns, idx, in.args.at(0)) : std::string();
    // (with a host the check is in the host, right after the clause's RAISEIF: the exit may be past the host's end)
    const bool pend_check_here = host == nullptr && pend_leave != 0 && in.pc == pend_leave &&
                                 (!pend_targets.empty() || (ensure_end != 0 && pend_leave != ensure_end));
    for (Region *r : regions) {
      if (in.pc == r->begin) {
        // a jump from outside to the region's first instruction lands here, before the protect call (jump_to)
        Ctx &pc = r->parent != nullptr ? *r->parent->ctx : oc;
        pc.body << "  (label \"p" << r->begin << "\")\n";
        // mixed mode: the ensure clause's exit (pend_leave) at the start of a region of the function's code takes its held
        // jumps before the region is entered (the check is in the function, not in the region)
        if (&pc == &oc && in.pc == pend_leave && pend_leave != 0 && r == region_at(in.pc) && pend_check_here) pend_leave_check(oc);
        flt_region_edge(pc, r->begin);  // (flt_catch_mode: the region reads the slots)
        if (!flt_rfret.empty()) flt_region_ask(pc, oc.fret);  // (flt_ret_region)
        if (!r->rec.empty()) emit_protect_nested(*r);
        else emit_protect(*r, pc);
      }
    }
    Region *here = region_at(in.pc);
    Ctx &c = here != nullptr ? *here->ctx : oc;
    c.pc = in.pc;
    c.line("");
    flt_switch(c);
    // Live roots: the fall-through from the instruction before clears the registers that die here (live_clears). Not
    // where an earlier instruction's code already did this one's (a run, an elided or fused instruction).
    if (auto lv = live_nil.fall.find(in.pc); lv != live_nil.fall.end() && here == nullptr && idx >= lit_run_end &&
                                             idx >= def_run_end && elided_pc != in.pc && fused_pc != in.pc) {
      c.body << nil_stores(c, lv->second) << "\n";
    }
    if (const VerLoop *vl = ver.at_head(idx); vl != nullptr && here == nullptr && idx >= lit_run_end && idx >= def_run_end) {
      std::map<std::uint32_t, std::string> flags;  // (unboxed Float locals)
      for (const auto &g : vl->guard) {
        if (const auto f = flt_local.find(g.first); f != flt_local.end()) flags[g.first] = f->second.flag;
      }
      emit_ver_guard(c, *vl, insns[vl->copy].pc, flags);
    }
    c.body << "  (label " << lbl(in.pc) << ")\n";
    try {
    if (oc.esc != nullptr && esc.pre.count(idx) != 0) c.body << esc.pre.at(idx);
    stk_pre(c, idx);
    // an operator the program defines at the top level is an Object method: the runtime's operator (mrbbc_binop) calls it
    // for the operands whose class has no operator of its own (nil, a Symbol, an object of a class of the program)
    // an EXT prefix only widens the operands of the next instruction, which the decoder has read in full
    if (ext_prefix(in)) continue;
    const std::vector<std::uint32_t> &x = in.args;
    // Unboxed Float locals (above): box what this instruction may read
    if (!flt_local.empty()) {
      const bool skipped = idx < def_run_end;
      if (!skipped && (loads(in.op) || in.op == mrb::OP_NOP || in.op == mrb::OP_JMP)) {
        const auto it = loads(in.op) ? flt_local.find(x[0]) : flt_local.end();
        if (it != flt_local.end()) c.line("(set " + it->second.flag + " (const bool 0))");
      } else if (!skipped && in.op == mrb::OP_MOVE) {
        if (!move_unbox(idx) && flt_local.count(x[0]) == 0) materialize(c, x[1]);
      } else if (!skipped && (float_operator(in.op) || in.op == mrb::OP_EQ || in.op == mrb::OP_ADDI ||
                              in.op == mrb::OP_SUBI || in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV)) {
        materialize(c, x[0]);
        if (in.op == mrb::OP_ADDILV || in.op == mrb::OP_SUBILV) materialize(c, x[1]);
        else if (in.op != mrb::OP_ADDI && in.op != mrb::OP_SUBI) materialize(c, x[0] + 1);
      } else if (!skipped && in.op == mrb::OP_RETURN && !oc.fret.empty() && flt_local.count(x[0]) != 0 && &c == &oc) {
        emit_fret_give(c, oc.fret, c.reg(x[0]), flt_local.at(x[0]));
      } else if (!skipped && (in.op == mrb::OP_JMPIF || in.op == mrb::OP_JMPNOT || in.op == mrb::OP_JMPNIL ||
                              in.op == mrb::OP_RETURN)) {
        materialize(c, x[0]);
      } else if (!skipped && (in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE ||
                              in.op == mrb::OP_RETSELF)) {
        // the locals die here (no block reads them)
      } else if (!skipped && fpin && in.op == mrb::OP_ENTER) {
        for (const auto &e : flt_local) {
          if (e.first != 1) materialize(c, e.first);  // (R1 keeps the staged accumulator: its slot gets an older value)
        }
      } else if (!skipped && flt_window_op(in)) {
        const RegUse u = flt_reg_use(in);
        for (unsigned r : u.use) materialize(c, r);
        for (unsigned r : u.def) {
          const auto it = flt_local.find(r);
          if (it != flt_local.end()) c.line("(set " + it->second.flag + " (const bool 0))");
        }
      } else {
        for (const auto &e : flt_local) materialize(c, e.first);
      }
    }
    if (pvf_own != nullptr && idx >= def_run_end) pvf_expose_reads(c, in, *pvf_own);  // (Float upvars)
    const bool getiv_here = idx >= def_run_end && getiv_site(idx);
    const int fret_kind = getiv_here ? 0 : fret_site(idx);
    const bool fret_here = getiv_here || fret_kind != 0;  // (flt_ret, Floats across calls)
    c.fret_name = fret_kind != 0 ? sym_at(irep, x[1], in.pc) : std::string();
    c.fret_meth = (fret_kind & kFretMeth) != 0;
    c.fret_acc = (fret_kind & kFretAcc) != 0;
    spec_site(c, in, tyf[idx]);  // (methods specialized by argument types)
    std::string fnew_done;
    if (fnew_site(idx)) {
      std::vector<std::pair<unsigned, Unboxed>> fargs;
      for (unsigned r = x[0] + 1; r <= x[0] + (x[2] & 0x0f); ++r) {
        const auto u = unboxed.find(r);
        if (u != unboxed.end()) fargs.emplace_back(r, u->second);
      }
      if (!fargs.empty()) fnew_done = emit_fnew_fast(c, x[0], x[2] & 0x0f, fargs);
      for (const auto &f : fargs) unboxed.erase(f.first);
    }
    auto jump_to = [&](std::size_t target) {
      if (!starts.count(target) && !ends.count(target)) {
        throw std::runtime_error("malformed: jump at pc " + std::to_string(in.pc) + " to " + std::to_string(target) +
                                 ", not an instruction");
      }
      Region *to = region_at(target);
      // mixed mode: a jump from or into an extra region is nested mode's, the others are the ensure's
      // (with a host, every jump is nested mode's: the base regions are the host's children)
      if (nest || host != nullptr || (mixed && ((here != nullptr && !here->rec.empty()) || (to != nullptr && !to->rec.empty())))) {
        // a jump inside the region of this instruction, or out of a region to its parent's code (an exit, through the
        // trampolines of finish_region), or into a nested region at its first instruction (its protect call is in this
        // function); anything else is refused
        if (to == here) return lbl(target);
        // a base region (the ensure's) leaves only where base_exit_ok says (a held jump runs the ensure clause first)
        if (here != nullptr && here->rec.empty() && (to == nullptr || !region_inside(to, here)) && !base_exit_ok(here, target)) {
          throw Refused("refused: a jump out of an ensure-protected body (pc " + std::to_string(in.pc) + " to " +
                        std::to_string(target) + ")");
        }
        if (here != nullptr && to != nullptr && to->parent == here && target == to->begin) {
          return std::string("\"p") + std::to_string(to->begin) + "\"";
        }
        if (here != nullptr && (to == nullptr || region_inside(here, to))) {
          here->exits.insert(target);
          return std::string("\"x") + std::to_string(target) + "\"";
        }
        // a jump to the first pc of a region whose protect call is in the code of an ancestor of this region, or of the function
        // (a `retry` in a rescue nested in the rescue clause it retries): out through the trampolines, and the dispatch of the
        // ancestor's level enters the region
        if (here != nullptr && to != nullptr && target == to->begin && (to->parent == nullptr || region_inside(here, to->parent))) {
          here->exits.insert(target);
          return std::string("\"x") + std::to_string(target) + "\"";
        }
        if (here == nullptr && to != nullptr && to->parent == nullptr && target == to->begin) {
          return std::string("\"p") + std::to_string(to->begin) + "\"";
        }
        // a region that starts at the target and whose parent is this code: its protect call is here, whatever region is
        // innermost at the target (regions that start together nest, and the outer one is entered first)
        for (const Region *x : regions) {
          if (x->begin == target && x->parent == here) return std::string("\"p") + std::to_string(target) + "\"";
        }
        throw Refused("refused: a jump into a nested protected region (pc " + std::to_string(in.pc) + " to " +
                      std::to_string(target) + ")");
      }
      if (to != here) {
        if (here != nullptr) {
          // a region's exit goes through a trampoline that records the target as its status (finish_region); see base_exit
          if (!base_exit_ok(here, target)) {
            throw Refused("refused: a jump out of an ensure-protected body (pc " + std::to_string(in.pc) + " to " +
                          std::to_string(target) + ")");
          }
          here->exits.insert(target);
          return std::string("\"x") + std::to_string(target) + "\"";
        }
        // a jump into a region goes to its first instruction, before its protect call
        if (target == to->begin) return std::string("\"p") + std::to_string(to->begin) + "\"";
        throw Refused("refused: a jump into the protected region (pc " + std::to_string(in.pc) + " to " +
                      std::to_string(target) + ")");
      }
      return lbl(target);
    };
    c.target = jump_to;
    // The method name of a SEND-family instruction (its symbol operand, index b).
    auto method_name = [&](std::uint32_t sym) { return sym_at(irep, sym, in.pc); };
    auto refuse_method = [&](const std::string &name, const std::string &why) {
      throw Refused("refused: " + std::string(in.name) + " of method '" + name + "' " + why + " (pc " +
                    std::to_string(in.pc) + ")");
    };
    // The ensure clause's exit (pend_leave, the instruction after its RAISEIF): a jump held in retpend (its target + 2) is taken
    // here, otherwise the clause falls through to the instruction. A JMP there and a fall-through into the code after the clause
    // do the same.
    if (pend_check_here && &c == &oc && host == nullptr) pend_leave_check(c);
    if (elided_pc == in.pc) {
      elided_pc = SIZE_MAX;
      continue;
    }
    if (vrest.on && idx >= def_run_end && emit_vrest(c, vrest, in, vr_failed.count(in.pc) != 0)) continue;
    bool lit_skip = idx < lit_run_end;  // lowered by the mrbbc_lit_run call of the run it is in
    if (!lit_skip && (kind == Kind::Class || kind == Kind::Main)) {
      std::string code;
      std::size_t j = idx;
      std::size_t ops = 0;
      const std::size_t names_before = sh.lit_names.size();
      make_run_stops();
      // (with unboxed Float locals, only loads into other registers: what boxes them or moves their pairs is per
      // instruction)
      auto lit_plain = [&](const mrb::Insn &d) {
        return flt_local.empty() || (loads(d.op) && !d.args.empty() && flt_local.count(d.args[0]) == 0);
      };
      while (j < insns.size() && (j == idx || (run_stops.count(insns[j].pc) == 0 && region_at(insns[j].pc) == here)) &&
             lit_plain(insns[j])) {
        const std::size_t before_len = code.size();
        if (ary_fuse(j).kind != AryFuse::kNone || vsites.arrays.count(j) != 0 || vsites.calls.count(j) != 0 ||
            !lit_code(insns[j], code)) {
          code.resize(before_len);
          break;
        }
        ++ops;
        ++j;
      }
      if (ops >= 4) {
        // add_data's NUL ends the code (MRBBC_LIT_END); the names table exists once a run does
        if (sh.lit_names.empty()) lit_name(sh, symbol_data(sh, "lit"));
        const std::string item = "mrbbc_lit" + std::to_string(sh.serial++);
        add_data(sh, item, code);
        const std::string tmp = "lit" + std::to_string(in.pc);
        c.add_slot(tmp, kV());
        c.line("(eval (call void &\"mrbbc_lit_run\" " + c.reg(0) + " @\"" + item + "\" @\"mrbbc_litnames\" $\"" + tmp + "\"))");
        lit_run_end = j;
        lit_skip = true;
      } else {
        // too short: the names it added are not in the table
        for (std::size_t k = names_before; k < sh.lit_names.size(); ++k) sh.lit_index.erase(sh.lit_names[k]);
        sh.lit_names.resize(names_before);
      }
    }
    if (!lit_skip && !sh.reflect_sites.empty()) emit_reflect_site(c, sh, irep, in);
    const std::streamoff vmark = c.body.tellp();  // where a fused call's fallback goes (emit_vargs_fallback)
    bool vtaken = false;
    pblk_enter(c, in.pc);  // a literal block given to a program method (pblk_sites)
    if (!lit_skip) switch (in.op) {
      case mrb::OP_NOP: break;
      case mrb::OP_ENTER:
        if ((kind == Kind::Method || kind == Kind::Block) && in.pc == 0) {
          // The prologue copied the parameters the call gave. With optional parameters, mruby's VM enters the body at the
          // jump for the count of optional arguments given: after ENTER there are opt+1 JMPs, the one at index k for k
          // given (k = argc - required, clamped to 0..opt), and the one at index opt jumps past all the defaults (vm.c's
          // `ci->pc += ...`). The JMP at index k is lowered as any JMP: it goes to the default of optional k.
          for (long j = 0; j < opt; ++j) {
            if (insns.size() < 2u + static_cast<std::size_t>(opt) || insns[1 + j].op != mrb::OP_JMP) {
              throw std::runtime_error("malformed: the optional parameters of " + fname + " are not followed by their jumps");
            }
          }
          if (opt > 0) {
            if (insns.size() < 2u + static_cast<std::size_t>(opt) || insns[1 + opt].op != mrb::OP_JMP) {
              throw std::runtime_error("malformed: the optional parameters of " + fname + " are not followed by their jumps");
            }
            for (long j = 0; j < opt; ++j) {
              const std::string taken = c.fresh();
              c.line("(let " + taken + " bool (lt.s long " + c.given + " (const long " + num(j + 1) + ")))");
              c.line("(if " + taken + " (then (goto " + lbl(insns[1 + j].pc) + ")))");
            }
            c.line("(goto " + lbl(insns[1 + opt].pc) + ")");
          }
        } else if (!(kind != Kind::Main && in.pc == 0) && x[0] != 0) {
          throw Refused("refused: ENTER with parameters is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_MOVE: {
        if (idx < def_run_end) break;  // the self copy of a def self.name in a run (def_run)
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[1]) + ")");
        // Unboxed Float locals (above): the pair moves with the value
        const auto to = flt_local.find(x[0]), from = flt_local.find(x[1]);
        const auto tmp = unboxed.find(x[1]);
        if (to != flt_local.end()) {
          if (tmp != unboxed.end()) {
            c.line("(set " + to->second.d + " " + tmp->second.d + ") (set " + to->second.flag + " " + tmp->second.flag +
                   ")");
          } else if (from != flt_local.end()) {
            c.line("(set " + to->second.d + " " + from->second.d + ") (set " + to->second.flag + " " +
                   from->second.flag + ")");
          } else {
            c.line("(set " + to->second.flag + " (const bool 0))");
          }
        } else if (from != flt_local.end() && move_unbox(idx)) {
          const Unboxed u{c.fresh(), c.fresh()};
          c.line("(let " + u.d + " double (i2f double (const " + wty() + " 0)))");
          c.line("(let " + u.flag + " bool (const bool 0))");
          c.line("(set " + u.d + " " + from->second.d + ") (set " + u.flag + " " + from->second.flag + ")");
          unboxed[x[0]] = u;
        } else if (tmp != unboxed.end() && fset_move(idx)) {
          unboxed[x[0]] = tmp->second;  // to a SETIDX that stores it unboxed (Float items of Arrays)
        } else if (tmp != unboxed.end()) {
          c.line("(if " + tmp->second.flag + " (then (eval (call void &\"mrbbc_flt_box\" " + c.reg(x[0]) + " " +
                 tmp->second.d + "))))");
        }
        if (tmp != unboxed.end()) unboxed.erase(tmp);
        break;
      }
      case mrb::OP_LOADSELF:  // R[a] = self, which is R[0] in every irep (the receiver of def self.name)
        if (idx < def_run_end) break;
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
        break;
      case mrb::OP_LOADI__1: store_int_const(c, c.reg(x[0]), -1); break;
      case mrb::OP_LOADI_0:
      case mrb::OP_LOADI_1:
      case mrb::OP_LOADI_2:
      case mrb::OP_LOADI_3:
      case mrb::OP_LOADI_4:
      case mrb::OP_LOADI_5:
      case mrb::OP_LOADI_6:
      case mrb::OP_LOADI_7:
        store_int_const(c, c.reg(x[0]), in.op - mrb::OP_LOADI_0);
        break;
      case mrb::OP_LOADI8: store_int_const(c, c.reg(x[0]), x[1]); break;
      case mrb::OP_LOADINEG: store_int_const(c, c.reg(x[0]), -static_cast<long long>(x[1])); break;
      case mrb::OP_LOADI16: store_int_const(c, c.reg(x[0]), s16(x[1])); break;
      case mrb::OP_LOADI32: {
        // (int32_t)(((uint32_t)b << 16) + c), as vm.c computes it
        std::uint32_t v = (x[1] << 16) + x[2];
        store_int_const(c, c.reg(x[0]), static_cast<std::int32_t>(v));
        break;
      }
      case mrb::OP_LOADSYM:
      case mrb::OP_SYMBOL: {
        // R[a] = Syms[b]: the symbol's name is a C string, so a name with a NUL byte is refused (the runtime prints the
        // name as mruby's inspect does, quoted when it is not a plain name)
        const std::string &name = in.op == mrb::OP_LOADSYM ? sym_at(irep, x[1], in.pc) : pool_at(irep, x[1], in.pc).s;
        if (in.op == mrb::OP_SYMBOL && pool_at(irep, x[1], in.pc).kind != mrb::Pool::Kind::Str)
          throw std::runtime_error("malformed: SYMBOL requires a string pool entry");
        if (name.find('\0') != std::string::npos) {
          throw Refused("refused: " + std::string(in.name) + " of a symbol with a NUL byte is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        c.line("(eval (call void &\"" + sym_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, name) + "))");
        break;
      }
      case mrb::OP_INTERN:
        c.line("(eval (call void &\"mrbbc_intern\" " + c.reg(x[0]) + " " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_FSTRING:
      case mrb::OP_STRING: {
        // R[a] = a new string of the pool entry b; FSTRING (a frozen string literal, the fork's
        // `# frozen_string_literal: true`) is a frozen one: any mutation of it raises FrozenError
        const mrb::Pool &k = pool_at(irep, x[1], in.pc);
        if (k.kind != mrb::Pool::Kind::Str) {
          throw std::runtime_error("malformed: STRING at pc " + std::to_string(in.pc) + " reads a pool entry that is not a string");
        }
        const std::string item = string_data(sh, k.s);
        // The right operand of the == (EQ) or != (a SEND of the builtin, the program defining no != of its own) right
        // after: `c == "("`. A temporary register that dies at the operator, so nothing else reads the String. When the
        // left operand is a String the operator compares bytes and keeps neither, so mrbbc_str_new_cmp passes the frozen
        // String of the literal (made once) instead of a new one; for any other left operand it makes the new String.
        // For an EQ in the same straight-line code (no jump lands on it, no region starts there), with no unboxed Float
        // about, the STRING makes nothing: the EQ compares the left operand with the literal's bytes (mrbbc_eq_strlit),
        // which makes the String only for a left operand that is not a String.
        bool cmp_arg = false;
        if (in.op == mrb::OP_STRING && x[0] >= irep.nlocals && x[0] >= 1 && idx + 1 < insns.size() && idx + 1 >= def_run_end &&
            idx + 1 >= lit_run_end) {
          const mrb::Insn &nx = insns[idx + 1];
          if (nx.op == mrb::OP_EQ && nx.args.at(0) + 1 == x[0]) {
            bool own = landing.count(nx.pc) == 0 && region_at(nx.pc) == here && nx.pc != pend_leave && unboxed.empty() &&
                       flt_local.empty() && (oc.esc == nullptr || esc.pre.count(idx + 1) == 0);
            for (const Region *r : regions) own = own && r->begin != nx.pc;
            if (own) {
              strlit_eq_idx = idx + 1;
              strlit_item = item;
              strlit_len = k.s.size();
              break;
            }
            cmp_arg = true;
          } else if (nx.op == mrb::OP_SEND) {
            cmp_arg = nx.args.at(0) + 1 == x[0] && nx.args.at(2) == 1 && sym_at(irep, nx.args.at(1), nx.pc) == "!=" &&
                      sh.defined.count("!=") == 0 && sh.native_names.count("!=") == 0 && !sh.dm_dynamic && !sh.dyn_names;
          }
        }
        if (cmp_arg) {
          c.line("(eval (call void &\"mrbbc_str_new_cmp\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                 num(static_cast<long long>(k.s.size())) + ") " + c.reg(x[0] - 1) + "))");
          break;
        }
        const char *make = in.op == mrb::OP_FSTRING ? "mrbbc_str_new_frozen" : "mrbbc_str_new";
        c.line("(eval (call void &\"" + std::string(make) + "\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
               num(static_cast<long long>(k.s.size())) + ")))");
        break;
      }
      case mrb::OP_STRCAT:
        // str_cat(R[a], R[a+1]): R[a] is a string; the operand is appended as its to_s (mrb_obj_as_string). The runtime
        // calls a to_s the program defines in the operand's class (mrbbc_strcat)
        c.line("(eval (call void &\"mrbbc_strcat\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        break;
      case mrb::OP_LOADNIL: store_tag(c, c.reg(x[0]), kTagNil); break;
      case mrb::OP_LOADTRUE: store_tag(c, c.reg(x[0]), kTagTrue); break;    // OP_LOADT in ops.h's spelling
      case mrb::OP_LOADFALSE: store_tag(c, c.reg(x[0]), kTagFalse); break;  // OP_LOADF
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV:
      case mrb::OP_EQ: case mrb::OP_LT: case mrb::OP_LE: case mrb::OP_GT: case mrb::OP_GE: {
        const int op = in.op == mrb::OP_ADD ? kOpAdd : in.op == mrb::OP_SUB ? kOpSub : in.op == mrb::OP_MUL ? kOpMul
                     : in.op == mrb::OP_DIV ? kOpDiv : in.op == mrb::OP_EQ ? kOpEq : in.op == mrb::OP_LT ? kOpLt
                     : in.op == mrb::OP_LE ? kOpLe : in.op == mrb::OP_GT ? kOpGt : kOpGe;
        // KnownInts: the right operand's constant, when R[a+1] holds one here
        const auto k = known[idx].find(x[0] + 1);
        const long long *rhs_known = k != known[idx].end() ? &k->second : nullptr;
        // Fused: the JMPIF or JMPNOT right after, on R[a], in the same function or region and reached only from here
        std::string cmp;
        if (comparison_op(in.op) && idx + 1 < insns.size()) {
          const mrb::Insn &nx = insns[idx + 1];
          bool ok = (nx.op == mrb::OP_JMPIF || nx.op == mrb::OP_JMPNOT) && nx.args.at(0) == x[0] &&
                    landing.count(nx.pc) == 0 && region_at(nx.pc) == here && nx.pc != pend_leave;
          for (const Region *r : regions) ok = ok && r->begin != nx.pc;
          if (ok) {
            cmp = c.fresh();
            c.line("(let " + cmp + " bool (const bool 0))");
            fused_pc = nx.pc;
            fused_var = cmp;
            fused_ctx = &c;
          }
        }
        if (strlit_eq_idx == idx) {
          // R[a] == the literal of the STRING before (left to this EQ): R[a+1] gets the String only when R[a] is not one
          strlit_eq_idx = SIZE_MAX;
          c.line("(eval (call void &\"mrbbc_eq_strlit\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" + strlit_item +
                 "\" (const long " + num(static_cast<long long>(strlit_len)) + ")))");
          set_cmp_from(c, cmp, c.reg(x[0]));
          break;
        }
        // Unboxed Floats: this operator's result stays a double for its reader; an operand that one left unboxed
        const bool unbox = (op == kOpAdd || op == kOpSub || op == kOpMul || op == kOpDiv) && float_unbox(idx);
        if (unbox) {
          c.pend_d = c.fresh();
          c.pend_flag = c.fresh();
          c.line("(let " + c.pend_d + " double (i2f double (const " + wty() + " 0)))");
          c.line("(let " + c.pend_flag + " bool (const bool 0))");
        }
        const auto ia = unboxed.find(x[0]), ib = unboxed.find(x[0] + 1);
        const Unboxed *ua = ia != unboxed.end() ? &ia->second : nullptr;
        const Unboxed *ub = ib != unboxed.end() ? &ib->second : nullptr;
        std::string done_u;
        if (ua != nullptr || ub != nullptr) {
          done_u = done_label(c);
          emit_unboxed_use(c, op, x[0], ua, ub, cmp, done_u);
        }
        {
          const TyScope facts(c, ty_of(idx, x[0]), ty_of(idx, x[0] + 1));
          c.ver_exit = ver_exit(c, ver, idx, c.ty_a, c.ty_b, unboxed, x[0], x[0] + 1);
          emit_binary(c, op, x[0], x[0] + 1, rhs_known, cmp);
          c.ver_exit.clear();
        }
        if (!done_u.empty()) c.line("(label " + done_u + ")");
        unboxed.erase(x[0]);
        unboxed.erase(x[0] + 1);
        if (unbox) unboxed[x[0]] = Unboxed{c.pend_d, c.pend_flag};
        c.pend_d.clear();
        c.pend_flag.clear();
        break;
      }
      case mrb::OP_ADDI: case mrb::OP_SUBI: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
        // ADDILV a b c: a is a local, b is working space, c the immediate (vm.c's OP_MATHILV)
      {
        const TyScope facts(c, ty_of(idx, x[0]), kTyNone);
        c.ver_exit = ver_exit(c, ver, idx, c.ty_a, kTySmall, unboxed, x[0], x[0]);
        emit_immediate(c, in.op == mrb::OP_ADDI || in.op == mrb::OP_ADDILV ? kOpAdd : kOpSub, x[0],
                       in.op == mrb::OP_ADDI || in.op == mrb::OP_SUBI ? x[1] : x[2]);
        c.ver_exit.clear();
        break;
      }
      case mrb::OP_LOADL: {
        // an integer or a Float constant of the pool (LOADI32's range or wider); other constants are refused
        if (x[1] >= irep.pool.size()) {
          throw std::runtime_error("malformed: LOADL at pc " + std::to_string(in.pc) + " reads pool entry " +
                                   std::to_string(x[1]) + " of " + std::to_string(irep.pool.size()));
        }
        const mrb::Pool &k = irep.pool[x[1]];
        if (k.kind == mrb::Pool::Kind::Float) {
          // a Float constant: its bits (IEEE 754 binary64) make the value. In the word layouts the boxed Float is made once,
          // into a zeroed static cell of the site (mrbbc_flt_lit), and copied from there afterwards.
          std::int64_t bits;
          std::memcpy(&bits, &k.f, sizeof bits);
          if (word_layout()) {
            const std::string item = "mrbbc_fltlit" + std::to_string(sh.ivar_ics++);
            const int bytes = g_value_bytes;
            sh.data << "(global \"" << item << "\" (array " << bytes << " char) " << bytes << " " << bytes
                    << " (static) (init (zero 0 " << bytes << ")))\n";
            const std::string cell = "@\"" + item + "\"";
            const std::string w = wty(), v = c.fresh(), p = c.fresh(), have = c.fresh(), d = c.fresh();
            c.line("(let " + p + " (ptr " + w + ") (offset " + cell + " 0))");
            c.line("(let " + v + " " + w + " (load " + w + " " + p + "))");
            c.line("(let " + have + " bool (ne " + w + " " + v + " " + wconst(0) + "))");
            c.line("(if " + have + " (then");
            c.line("(let " + d + " (ptr " + w + ") (offset " + c.reg(x[0]) + " 0))");
            c.line("(store " + w + " " + d + " " + v + ")");
            c.line(") (else (eval (call void &\"mrbbc_flt_lit\" " + c.reg(x[0]) + " " + cell + " (const long_long " +
                   num(bits) + ")))))");
          } else {
            c.line("(eval (call void &\"mrbbc_flt_new\" " + c.reg(x[0]) + " (const long_long " + num(bits) + ")))");
          }
          break;
        }
        std::int64_t value = k.i;
        if (k.kind == mrb::Pool::Kind::BigInt) {
          if (!bigint_value(k, value)) {
            // past 64 bits: the record (length, base, digits) is parsed at run time into a Bignum (mrbbc_bigint_lit)
            const std::string item = "mrbbc_bigint" + std::to_string(sh.serial++);
            add_data(sh, item, k.s);
            c.line("(eval (call void &\"mrbbc_bigint_lit\" " + c.reg(x[0]) + " @\"" + item + "\" (const long " +
                   num(static_cast<long long>(k.s.size())) + ")))");
            break;
          }
        } else if (k.kind != mrb::Pool::Kind::Int) {
          throw Refused("refused: LOADL of a string constant is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        store_int_const(c, c.reg(x[0]), value);
        break;
      }
      case mrb::OP_RANGE_INC:
      case mrb::OP_RANGE_EXC:
        c.line("(eval (call void &\"mrbbc_range_new\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) +
               " (const int " + num(in.op == mrb::OP_RANGE_EXC ? 1 : 0) + ")))");
        break;
      case mrb::OP_ARRAY:
      case mrb::OP_ARRAY2: {
        // R[a] = [R[a] .. R[a+b-1]] (ARRAY), [R[b] .. R[b+c-1]] (ARRAY2)
        const unsigned src = in.op == mrb::OP_ARRAY ? x[0] : x[1], n = in.op == mrb::OP_ARRAY ? x[1] : x[2];
        // A literal array that does not escape (ary_fuse) is never made. A builtin call's answer comes from the registers
        // (min, max and sum run the builtin's loop on them: mrbbc_vals_minmax, mrbbc_vals_sum), and the SEND does nothing.
        // A near GETIDX's constant index takes its register (or nil) here; a register index is mrbbc_vals_aref's, which
        // makes the array only for an index that is not an Integer. Both run before the index's instruction, which may
        // overwrite an item (R[a+1]) and still runs; the GETIDX does nothing. A far GETIDX's items are copied to a slot
        // of this function here, which the GETIDX's mrbbc_vals_aref reads.
        // a multi_ret method asked for its values: items 1 .. n-1 to the caller's registers after ret, item 0 in R[a]
        if (!oc.mret.empty() && idx + 1 < insns.size() &&
            (insns[idx + 1].op == mrb::OP_RETURN || insns[idx + 1].op == mrb::OP_RETURN_BLK) &&
            insns[idx + 1].args.at(0) == x[0] && n == multi_ret(sh, irep)) {
          const std::string on = c.fresh();
          c.line("(let " + on + " bool (ne long " + oc.mret + " (const long 0)))");
          c.line("(if " + on + " (then");
          for (unsigned i = 1; i < n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset %0 " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
          }
          if (src != x[0]) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(src) + ")");
          c.line(") (else");
          lower_array(c, x[0], src, n);
          c.line("))");
          break;
        }
        // an argument of a self call that takes it as values (vargs_sites): the items to a slot, no array
        if (emit_vargs_array(c, vsites, idx, x[0], src)) break;
        const AryFuse fuse = ary_fuse(idx);
        if (fuse.kind == AryFuse::kSend) {
          const std::string &mname = fuse.name;
          sh.shadow.insert(mname);
          if (mname == "min" || mname == "max") {
            c.line("(eval (call void &\"mrbbc_vals_minmax\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) +
                   ") (const int " + num(mname == "max" ? 1 : 0) + ")))");
          } else if (mname == "sum") {
            c.line("(eval (call void &\"mrbbc_vals_sum\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) + ")))");
          } else if (mname == "first" || mname == "last") {
            const unsigned r = mname == "first" ? src : src + n - 1;
            if (r != x[0]) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(r) + ")");
          } else if (mname == "empty?") {
            store_tag(c, c.reg(x[0]), kTagFalse);
          } else {
            store_int_const(c, c.reg(x[0]), n);
          }
          elided_pc = insns[fuse.at].pc;
          break;
        }
        if (fuse.kind == AryFuse::kNear) {
          if (fuse.konst) {
            const long long k = fuse.k < 0 ? fuse.k + n : fuse.k;
            if (k < 0 || k >= static_cast<long long>(n)) {
              store_tag(c, c.reg(x[0]), kTagNil);
            } else if (src + k != x[0]) {
              c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(src + static_cast<unsigned>(k)) + ")");
            }
          } else {
            c.line("(eval (call void &\"mrbbc_vals_aref\" " + c.reg(x[0]) + " " + c.reg(src) + " (const long " + num(n) +
                   ") " + c.reg(insns[idx + 1].args.at(1)) + "))");
          }
          elided_pc = insns[fuse.at].pc;
          break;
        }
        if (fuse.kind == AryFuse::kFar) {
          const std::string slot = "items" + c.uniq();
          c.add_slot(slot, kV() * n);
          for (unsigned i = 0; i < n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + slot + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(src + i) + ")");
          }
          far_getidx[insns[fuse.at].pc] = {slot, n};
          break;
        }
        lower_array(c, x[0], src, n);
        break;
      }
      case mrb::OP_ARYPUSH:
        // push R[a+1] .. R[a+b] onto the array in R[a]
        for (std::uint32_t i = 0; i < x[1]; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1 + i) + "))");
        }
        break;
      case mrb::OP_ARYCAT: {
        // R[a] = R[a] + splat(R[a+1]) (vm.c's ARYCAT): the splat itself when R[a] is nil (a splat of arguments, `f(*x)`).
        // When the next instruction is a send, __send__ or public_send of the program's own lookup with these as its
        // splat (`send(*DISPATCH[op])`, optcarrot's CPU per instruction), the call copies the elements out before any
        // code runs and nothing keeps the array, so an Array splatted alone is passed as it is (mrbbc_ary_cat_arg), not
        // copied.
        bool arg_only = false;
        if (x[0] > 0 && idx + 1 < insns.size()) {
          const mrb::Insn &nx = insns[idx + 1];
          // a self call only in a method or a block, where a send of these names is the builtin (self_builtin)
          const bool self_ok = nx.op == mrb::OP_SSEND && (kind == Kind::Method || kind == Kind::Block);
          if ((nx.op == mrb::OP_SEND || self_ok) && nx.args.size() >= 3 && nx.args[0] + 1 == x[0] && nx.args[2] == 15) {
            SendMode mode = SendMode::kDirect;
            const std::string nn = method_name(nx.args[1]);
            arg_only = send_family(nn, mode) && sh.defined.count(nn) == 0;
          }
        }
        c.line("(eval (call void &\"" + std::string(arg_only ? "mrbbc_ary_cat_arg" : "mrbbc_ary_cat") + "\" " +
               c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        break;
      }
      case mrb::OP_ARYSPLAT:
        // R[a] = splat(R[a]): an array as a copy, nil as [], another value as [value] (vm.c's mrb_ary_splat)
        c.line("(eval (call void &\"mrbbc_splat\" " + c.reg(x[0]) + " " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_APOST: {
        // `a, *b, c = x` after the pre elements: R[a+1+k] = the k-th trailing element, then R[a] = the rest (vm.c's OP_APOST).
        // The elements are read from R[a] before it is replaced; B is the number of leading elements, C the trailing ones.
        const long pre = static_cast<long>(x[1]), post = static_cast<long>(x[2]);
        for (long k = 0; k < post; ++k) {
          c.line("(eval (call void &\"mrbbc_apost_elt\" " + c.reg(x[0] + 1 + static_cast<unsigned>(k)) + " " + c.reg(x[0]) +
                 " (const long " + std::to_string(pre) + ") (const long " + std::to_string(post) + ") (const long " +
                 std::to_string(k) + ")))");
        }
        c.line("(eval (call void &\"mrbbc_apost_rest\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " (const long " +
               std::to_string(pre) + ") (const long " + std::to_string(post) + ")))");
        break;
      }
      case mrb::OP_AREF:
        // R[a] = R[b][c] as vm.c gives it (the destructuring `a, b = x`): an array's element c, and for a value that is not
        // an array, the value itself at c = 0 and nil otherwise; at a multi_ret site the value is R[b+c] already
        if (mret_arefs.count(in.pc) != 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(mret_arefs.at(in.pc)) + ")");
          break;
        }
        c.line("(eval (call void &\"mrbbc_aref\" " + c.reg(x[0]) + " " + c.reg(x[1]) + " (const long " + num(x[2]) + ")))");
        break;
      case mrb::OP_GETIDX:
      case mrb::OP_GETIDX0: {
        // R[a] = R[a][R[a+1]] (GETIDX), R[a] = R[b][0] (GETIDX0; the scratch register a+1 of the VM's fallback is not
        // needed by the runtime). An Array with an Integer index in range is read inline (emit_ary_get), unless the
        // program defines a [] (the runtime's Array#[] does not look one up, as mruby's OP_GETIDX does not, so this
        // only keeps the inline path to the plain programs).
        const bool zero_idx = in.op == mrb::OP_GETIDX0;
        const bool fgive = fidx_site(idx);  // (Float items of Arrays: the pair first, as every path after it reads it)
        const Unboxed give = fgive ? unboxed_pair(c) : Unboxed{};
        // an item of a parameter its caller passed as values (vargs_body): the slot's, then past this code
        const std::string vdone = emit_vargs_getidx(c, sh, irep, in);
        // a far GETIDX of a literal array that is not made (ary_fuse) reads its items' slot
        if (!zero_idx) {
          const auto far = far_getidx.find(in.pc);
          if (far != far_getidx.end()) {
            c.line("(eval (call void &\"mrbbc_vals_aref\" " + c.reg(x[0]) + " $\"" + far->second.first + "\" (const long " +
                   num(far->second.second) + ") " + c.reg(x[0] + 1) + "))");
            break;
          }
        }
        std::string done;
        if (ary_index_inline() && sh.defined.count("[]") == 0 && sh.native_names.count("[]") == 0) {
          done = done_label(c);
          emit_ary_get(c, c.reg(x[0]), c.reg(zero_idx ? x[1] : x[0]), zero_idx ? std::string() : c.reg(x[0] + 1), 0, done,
                       fgive ? &give : nullptr, sh.fitems);
        }
        if (zero_idx) c.line("(eval (call void &\"mrbbc_getidx0\" " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        else c.line("(eval (call void &\"mrbbc_getidx_at\" " + c.reg(x[0]) + "))");
        if (!done.empty()) c.line("(label " + done + ")");
        if (!vdone.empty()) c.line("(label " + vdone + ")");
        if (fgive) unboxed[x[0]] = give;
        break;
      }
      case mrb::OP_SETIDX: {
        // R[a][R[a+1]] = R[a+2]; the value of the assignment is left in R[a] (vm.c). An Array that is not frozen with an
        // Integer index in range is written inline (emit_ary_set), unless the program defines a []= (as for GETIDX).
        std::string done;
        if (const auto fu = unboxed.find(x[0] + 2); fu != unboxed.end()) {  // (Float items of Arrays: fset_at)
          done = done_label(c);
          emit_ary_set_flt(c, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), fu->second, done);
          unboxed.erase(fu);
        }
        if (ary_index_inline() && sh.defined.count("[]=") == 0 && sh.native_names.count("[]=") == 0) {
          if (done.empty()) done = done_label(c);
          emit_ary_set(c, c.reg(x[0]), c.reg(x[0] + 1), c.reg(x[0] + 2), done);
        }
        c.line("(eval (call void &\"mrbbc_setidx\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " " + c.reg(x[0] + 2) +
               "))");
        if (!done.empty()) c.line("(label " + done + ")");
        c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(x[0] + 2) + ")");
        break;
      }
      case mrb::OP_ALIAS: {
        if (kind != Kind::Main && kind != Kind::Class)
          throw Refused("refused: ALIAS outside a class body or the main program (pc " + std::to_string(in.pc) + ")");
        const std::string name = sym_at(irep, x[0], in.pc), old = sym_at(irep, x[1], in.pc);
        if ((!plain_symbol(name) && !operator_symbol(name)) || (!plain_symbol(old) && !operator_symbol(old)))
          throw Refused("refused: ALIAS of a name that is not plain or an operator (pc " + std::to_string(in.pc) + ")");
        // in a `class << obj` body (self is obj): an alias among obj's singleton methods
        const char *fn = sh.sclass_bodies.count(&irep) != 0 ? "mrbbc_alias_singleton" : "mrbbc_alias";
        c.line("(eval (call void &\"" + std::string(fn) + "\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" @\"" +
               symbol_data(sh, old) + "\"))");
        break;
      }
      case mrb::OP_METHOD:
        // the body of a wide def (wide_def): the DEF after it defines it, and R[a] is not read past that DEF
        if (wide_def(insns, idx) == nullptr) {
          throw Refused("refused: opcode METHOD other than a def's is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_DEF:
      case mrb::OP_TDEF:
      case mrb::OP_SDEF: {
        // R[a] = the symbol of the method Syms[b], defined as the body of child c on the target class (Object here, the
        // only class a program of this subset defines methods on); the body is a function of its own (mrb_m<number>).
        // DEF is the second half of a wide def (TCLASS a; METHOD a+1 c; DEF a b), whose c is the METHOD's. SDEF defines
        // it on the singleton class of R[a] (a class or an ordinary object; mrbbc_def_singleton raises TypeError for another
        // receiver).
        if (idx < def_run_end) break;  // a def of the run an earlier TDEF's table call defined (def_run)
        std::uint32_t child = 0;
        bool singleton = in.op == mrb::OP_SDEF;
        if (in.op == mrb::OP_TDEF || in.op == mrb::OP_SDEF) {
          child = x[2];
        } else {
          const std::size_t m = before(insns, idx);  // the METHOD
          if (m == insns.size() || wide_def(insns, m) != &in) {
            throw Refused("refused: opcode DEF other than a def's is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          child = insns[m].args[1];
          singleton = wide_sdef(insns, m);  // SCLASS a; METHOD a+1 c; DEF a sym is SDEF a sym c
        }
        const mrb::Irep &body = child_at(irep, child, in.pc);
        const std::string name = method_name(x[1]);
        // a def goes to Object at the top level, and to the class body's own class (self) in a class body
        // in a class block (Shared::class_blocks) a def goes to the new class, self (mrbbc_def_in_block); `def obj.m` defines a
        // singleton method of obj anywhere
        const bool class_block = kind == Kind::Block && sh.class_blocks.count(&irep) != 0;
        unsigned sdef_recv = x[0];
        // in the literal block of instance_eval or instance_exec a def is a singleton method of self (the receiver)
        const auto ib = sh.instance_blocks.find(&irep);
        if (kind == Kind::Block && !singleton && !class_block && ib != sh.instance_blocks.end() &&
            sh.defined.count(ib->second) == 0) {
          singleton = true;
          sdef_recv = 0;
        }
        if (kind != Kind::Main && kind != Kind::Class && !singleton && !class_block)
          refuse_method(name, "is defined in a method or a block (not lowered yet)");
        if (!plain_symbol(name) && !operator_symbol(name)) refuse_method(name, "has a name that is not plain (not lowered yet)");
        Params bp;
        if (!body_params(body, bp) || !block_param_unread(body, bp, true)) refuse_method(name, "has a block parameter (&b) (not lowered yet)");
        // the counts of vm.c's check: the required and post parameters at least, and the rest's -1 or the most (the
        // required, optional and post ones); the flags: bit 0 says the method takes keyword arguments, bit 1 that it has
        // only required parameters (vm.c's ENTER fast path, see fast_params)
        const int flags = static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0);
        // TDEFs that follow with the same a and the same target, and no jump, handler or region boundary between them,
        // are defined by one mrbbc_def_table call (how: 0 a class body's def, 1 a `class << self` body's, 2 a top-level
        // one, 3 a class block's); only the last one's symbol is stored, as R[a] is written by each
        const bool sdef_run = in.op == mrb::OP_SDEF && idx > 0 && self_copy(insns[idx - 1], x[0]);
        if ((!singleton && in.op == mrb::OP_TDEF) || sdef_run) {
          // 4: `def self.name` (mrbbc_def_singleton on self, which the MOVE before each SDEF copies to R[a])
          const int how = sdef_run ? 4 : class_block ? 3 : sh.sclass_bodies.count(&irep) != 0 ? 1 : kind == Kind::Class ? 0 : 2;
          std::vector<DefRow> rows{{name, number_of(sh.method_ids, body, "method"), bp.req + bp.post,
                                    bp.rest != 0 ? -1L : bp.len(), flags}};
          const std::size_t j = def_run(idx, rows);
          if (rows.size() >= 2) {
            c.line("(eval (call void &\"mrbbc_def_table\" " + c.reg(0) + " " + def_table(sh, rows) + " " +
                   (how == 4 ? c.reg(0) : std::string("$\"visibility\"")) + " (const int " + num(how) + ")))");
            if (!reg_overwritten(j, x[0]))
              c.line("(eval (call void &\"" + sym_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, rows.back().name) + "))");
            def_run_end = j;
            break;
          }
        }
        const std::string id = "(const int " + num(number_of(sh.method_ids, body, "method")) + ") (const long " +
                               num(bp.req + bp.post) + ") (const long " + (bp.rest != 0 ? std::string("-1") : num(bp.len())) +
                               ") (const int " + num(flags) + ")";
        if (singleton) {
          c.line("(eval (call void &\"mrbbc_def_singleton\" " + c.reg(sdef_recv) + " @\"" + symbol_data(sh, name) + "\" " + id + "))");
        } else if (class_block) {
          c.line("(eval (call void &\"mrbbc_def_in_block\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " + id +
                 " $\"visibility\"))");
        } else if (sh.sclass_bodies.count(&irep) != 0) {
          // a def in a `class << self` body: a singleton method of self (R0), public or private as the body's visibility says
          c.line("(eval (call void &\"mrbbc_def_singleton_mode\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " + id +
                 " $\"visibility\"))");
        } else if (kind == Kind::Class) {
          c.line("(eval (call void &\"" + sym_fn("mrbbc_def_in_mode") + "\" " + c.reg(0) + " " + sym_arg(sh, name) + " " + id + " $\"visibility\"))");
        } else {
          c.line("(eval (call void &\"mrbbc_def_mode\" @\"" + symbol_data(sh, name) + "\" " + id + " $\"visibility\"))");
        }
        if (!reg_overwritten(idx + 1, x[0])) c.line("(eval (call void &\"" + sym_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, name) + "))");
        break;
      }
      case mrb::OP_LAMBDA:
      case mrb::OP_BLOCK: {
        if (iter_blocks.count(in.pc) != 0) break;  // made by its iter_inline site (emit_iter_closure)
        if (in.op == mrb::OP_BLOCK && pblk_block(c, in.pc, x[0])) break;  // a record of this frame (pblk_sites)
        // R[a] = a lambda or a block made from child b: the closure is a slot of this frame (mrbbc_block fills it: the block's number,
        // a copy of R(0), and the frame), and the value is its address with the BLK tag
        const mrb::Irep &body = child_at(irep, x[1], in.pc);
        // a site whose last Proc is dead when it runs again (clo_reuse_sites): the closure is remade in place
        if (clo_reuse.count(in.pc) != 0) c.line("(eval (call void &\"mrbbc_clo_recycle\" $\"clo" + std::to_string(in.pc) + "\"))");
        // a lambda with no read of its creator's locals, block or RETURN_BLK, and no catch table or keyword/block parameters is a
        // strict closure with no frame of its creator (mrbbc_lambda: arity checked, its return leaves the lambda)
        if (in.op == mrb::OP_LAMBDA && lambda_is_strict(body)) {
          const std::string clo = "clo" + std::to_string(in.pc);
          c.add_slot(clo, kV());
          Params lp;
          body_params(body, lp);
          const long min = lp.req + lp.post, max = lp.rest != 0 ? -1 : lp.len();
          c.line("(eval (call void &\"mrbbc_lambda\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + c.reg(0) + " (const long " + num(min) + ") (const long " +
                 num(max) + ")))");
          break;
        }
        // any other lambda is a block made here, with the lambda's arity (mrbbc_lambda_arity, after the closure is made) and
        // its parameters bound as a method's (no splat of one Array argument: the prologue's strict bind). A return or a break
        // in its own body leaves the lambda (the RETURN_BLK and BREAK cases); a return in a block within it is refused.
        Params lam_params;
        const bool lam_arity = in.op == mrb::OP_LAMBDA && body_params(body, lam_params) && lam_params.kd == 0 && !lam_params.kdict;
        if (in.op == mrb::OP_LAMBDA) {
          for (const mrb::Insn &b : mrb::decode_iseq(body)) {
            // OP_RETURN with b == 0 is the body's final value (every body ends with one); any other return kind is explicit
            const bool explicit_return = b.op == mrb::OP_RETURN && b.args.size() > 1 && b.args[1] != 0;
            if (explicit_return)
              throw Refused("refused: a lambda with return or break is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          for (const mrb::Irep &child : body.reps) {
            if (subtree_has(child, [](const mrb::Insn &i) { return i.op == mrb::OP_RETURN_BLK; }))
              throw Refused("refused: a return in a block within a lambda is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
        }
        const std::string clo = "clo" + std::to_string(in.pc);
        c.add_slot(clo, kV());  // unused by the runtime, which makes the closure (Clo) on the heap
        if (sh.depth.at(&body) > kMaxDepth) {
          throw Refused("refused: a block nested more than " + std::to_string(kMaxDepth) + " levels is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        // the home of the block: this frame for a method or the main program, the block's own home for a block
        const std::string home = kind == Kind::Block ? "%4" : "$\"frame\"";
        const std::string self_op = c.reg(0);
        if (kind == Kind::Block) {
          // a block made by a block: the new block's level 1 is this block's creator (%3), and its disp is that and this
          // block's disp (%5, of depth-1 entries; see mrbbc_block_nested)
          c.line("(eval (call void &\"mrbbc_block_nested\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + self_op + " $\"frame\" " + home + " %3 %5 (const long " +
                 num(sh.depth.at(&irep) - 1) + ")))");
          if (c.heap) c.line("(eval (call void &\"mrbbc_clo_own_nested\" " + c.reg(x[0]) + " (const long " + num(sh.depth.at(&irep) - 1) + ")))");
        } else {
          c.line("(eval (call void &\"mrbbc_block\" " + c.reg(x[0]) + " $\"" + clo + "\" (const long " +
                 num(number_of(sh.block_ids, body, "block")) + ") " + self_op + " $\"frame\" " + home + "))");
          if (c.heap) c.line("(eval (call void &\"mrbbc_clo_own_top\" " + c.reg(x[0]) + "))");
        }
        if (lam_arity) {
          const long min = lam_params.req + lam_params.post, max = lam_params.rest != 0 ? -1 : lam_params.len();
          c.line("(eval (call void &\"mrbbc_lambda_arity\" " + c.reg(x[0]) + " (const long " + num(min) + ") (const long " +
                 num(max) + ")))");
        }
        break;
      }
      case mrb::OP_HASH: {
        // R[a] = a new hash of the b pairs R[a], R[a+1], ... (key, value); built in a slot first, as R[a] is the first key
        const std::string h = "hash" + std::to_string(in.pc);
        c.add_slot(h, kV());
        if (x[1] != 0) c.reg(x[0] + 2 * x[1] - 1);  // (checks the last register is in the frame)
        c.line("(eval (call void &\"mrbbc_hash_lit\" " + c.reg(x[0]) + " $\"" + h + "\" " + c.reg(x[0]) + " (const long " +
               num(x[1]) + ")))");
        break;
      }
      case mrb::OP_HASHADD:
        // R[a] gets the b pairs R[a+1], R[a+2], ... (vm.c's HASHADD: a hash made by HASH or HASHCAT, set key by key)
        for (std::uint32_t i = 0; i < x[1]; ++i) {
          c.line("(eval (call void &\"mrbbc_hash_set\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1 + 2 * i) + " " +
                 c.reg(x[0] + 2 + 2 * i) + "))");
        }
        break;
      case mrb::OP_HASHCAT:
        // R[a] takes the pairs of R[a+1], a hash or nil (vm.c's mrb_hash_merge of the splat `**h`; nil raises TypeError). In a
        // program that defines to_hash, an object whose class has it is converted with it first, as CRuby's `**obj` does
        // (mrbbc_hash_cat_conv: the result must be a Hash; the pinned mruby does not convert)
        c.line("(eval (call void &\"" + std::string(sh.defined.count("to_hash") != 0 ? "mrbbc_hash_cat_conv" : "mrbbc_hash_cat") +
               "\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
        break;
      case mrb::OP_KEY_P:
      case mrb::OP_KARG: {
        // KEY_P a b: R[a] = whether the keyword hash has the key Syms[b]; KARG a b: R[a] = the key's value, removed from the
        // hash (ArgumentError "missing keyword" when it has none). The hash is R(len+1) of this body.
        if (c.kdict == 0) throw std::runtime_error("malformed: " + std::string(in.name) + " in a body with no keyword parameters");
        const std::string fn = in.op == mrb::OP_KEY_P ? "mrbbc_key_p" : "mrbbc_karg";
        c.line("(eval (call void &\"" + fn + "\" " + c.reg(x[0]) + " " + c.reg(c.kdict) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\"))");
        break;
      }
      case mrb::OP_MATCHERR:
        // a case/in with no else: NoMatchingPatternError unless R[a] (the match) is truthy (vm.c's MATCHERR)
        c.line("(eval (call void &\"mrbbc_matcherr\" " + c.reg(in.args[0]) + "))");
        break;
      case mrb::OP_KEYEND:
        // ArgumentError "unknown keyword" for a key the call gave and the body did not take (vm.c's KEYEND)
        if (c.kdict == 0) throw std::runtime_error("malformed: KEYEND in a body with no keyword parameters");
        c.line("(eval (call void &\"mrbbc_keyend\" " + c.reg(c.kdict) + "))");
        break;
      case mrb::OP_BLKPUSH: {
        // R[a] = the block of this method (vm.c: a nil block is "unexpected yield"); the method's own block (level 0) is %2.
        // In a block made directly by a method (level 1) or by a block of one (level 2), the method's block is its register
        // R(block_slot) in the method's frame (%3 or %4, the home, where the method's ENTER copied it). vm.c's operand b
        // gives that register as m1, r, m2 and kd (the method's parameters): it must be the method's block slot.
        const unsigned lv = x[1] & 0xf;
        if (kind == Kind::Method && lv == 0 && pblk_push(c, x[0])) break;  // (a second entry's block is a record, pblk_push)
        if (kind == Kind::Method && lv == 0) {
          c.line("(eval (call void &\"mrbbc_blk_load\" " + c.reg(x[0]) + " %2))");
          break;
        }
        const bool level1 = kind == Kind::Block && lv == 1 && sh.depth.at(&irep) == 1 && sh.method_blocks.count(&irep) != 0;
        // (a block at any depth n >= 2 under the method reads it at level n: the home, %4, is the method's frame there too)
        const bool level2 = kind == Kind::Block && lv >= 2 && static_cast<int>(lv) == sh.depth.at(&irep) &&
                            sh.block_method.count(&irep) != 0 && sh.frame_owner.at(&irep) == sh.block_method.at(&irep);
        if (!level1 && !level2) {
          throw Refused("refused: BLKPUSH of a block other than the method's own is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        const mrb::Irep *method = sh.block_method.at(&irep);
        const long slot = params_of(*method).block_slot();
        const long m1 = (x[1] >> 11) & 0x3f, r = (x[1] >> 10) & 0x1, m2 = (x[1] >> 5) & 0x1f, kd = (x[1] >> 4) & 0x1;
        if (m1 + r + m2 + kd + 1 != slot) {
          throw Refused("refused: BLKPUSH of a block of another method is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset " + (level1 ? "%3" : "%4") + " " + num(kV() * slot) + "))");
        c.line("(eval (call void &\"mrbbc_blk_load\" " + c.reg(x[0]) + " " + p + "))");
        break;
      }
      case mrb::OP_BLKCALL: {
        // R[a] = R[a].call(R[a+1] .. R[a+b]): the block's number picks the function, as a self call's method does
        const unsigned n = x[1];
        if (pblk_direct(c, in.pc, x[0], n, false)) break;  // a second entry's yield calls its site's block (pblk_direct)
        const std::string argv = "argv" + std::to_string(in.pc);
        c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
        for (unsigned i = 1; i <= n; ++i) {
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
          c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
        }
        c.line("(eval (call void &\"mrbbc_yield\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv +
               "\" (const long " + num(n) + ")))");
        emit_unwind_check(c);
        break;
      }
      case mrb::OP_GETUPVAR:
      case mrb::OP_SETUPVAR: {
        if (pvf_upvar(c, idx)) break;  // (Float upvars)
        // GETUPVAR a b c: R[a] = the register b of the frame c levels out; SETUPVAR: the other way. Level 0 is the frame
        // the block was made in (%3); a deeper level would need the frame's own link, which is not lowered yet.
        // Level 1 from a block that a method makes directly is the method's own block slot (R(arity+1)), which mruby's
        // `super` reads when it passes the method's block to a call in the block (gen_blkmove). That read is nil in mruby
        // 4.0.0 (the method's proc has no environment, so the upvar of its level is nil): this is lowered as nil, and
        // only for that register.
        if (kind == Kind::Block && x[2] == 1 && in.op == mrb::OP_GETUPVAR && sh.method_blocks.count(&irep) != 0) {
          const mrb::Irep *method = sh.block_method.at(&irep);
          if (static_cast<long>(x[1]) == params_of(*method).block_slot()) {
            // a define_method body's super passes the block of the method the body was made in, as CRuby's does (the
            // method's frame, which the body's closure keeps)
            if (dm_body != nullptr) {
              const std::string p = c.fresh();
              c.line("(let " + p + " (ptr unsigned_char) (offset %3 " + num(kV() * static_cast<long long>(x[1])) + "))");
              c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
              break;
            }
            store_tag(c, c.reg(x[0]), kTagNil);
            break;
          }
        }
        // In a block that a block makes (depth 2), level 1 is the frame the chain starts in (%4, the BLOCK passes it on), and
        // level 2 is past the method's env: the implicit block of a super there is nil, as mruby's level-2 upvar is (the
        // method's proc has no environment above it). Only the frame's own registers (its locals) are read.
        if (kind == Kind::Block && sh.depth.at(&irep) == 2 && x[2] == 2 && in.op == mrb::OP_GETUPVAR &&
            sh.block_method.count(&irep) != 0 && static_cast<long>(x[1]) == params_of(*sh.block_method.at(&irep)).block_slot()) {
          // (in a define_method body or a block in it, CRuby's block: the method's, in the home %4)
          if (dm_body != nullptr) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset %4 " + num(kV() * static_cast<long long>(x[1])) + "))");
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
            break;
          }
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        if (kind == Kind::Block && sh.depth.at(&irep) == 2 && x[2] == 1) {
          const mrb::Irep *owner = sh.frame_owner.at(&irep);
          if (x[1] >= owner->nlocals) {
            throw Refused("refused: " + std::string(in.name) + " of a register past the locals of the frame it reads is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset %4 " + num(kV() * static_cast<long long>(x[1])) + "))");
          if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
          else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
          break;
        }
        // A block nested three or more deep reads level L >= 1 from its closure's frames: disp[L-1] is the frame of the L-th
        // scope out (mrbbc_upframe, see mrbbc_block_nested). The register must be one of that body's locals.
        if (kind == Kind::Block && sh.depth.at(&irep) >= 3 && x[2] >= 1) {
          if (x[2] > static_cast<unsigned>(sh.depth.at(&irep)) - 1u) {
            throw std::runtime_error("malformed: " + std::string(in.name) + " at pc " + std::to_string(in.pc) + " past the outermost scope");
          }
          const mrb::Irep *owner = upvar_body(sh, irep, x[2]);
          if (x[1] >= owner->nlocals) {
            throw Refused("refused: " + std::string(in.name) + " of a register past the locals of the frame it reads is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          const std::string fp = c.fresh(), p = c.fresh();
          c.line("(let " + fp + " (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_upframe\" %5 (const long " +
                 num(static_cast<long long>(x[2]) - 1) + ")))");
          c.line("(let " + p + " (ptr unsigned_char) (offset " + fp + " " + num(kV() * static_cast<long long>(x[1])) + "))");
          if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
          else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
          break;
        }
        if (kind != Kind::Block || x[2] != 0) {
          throw Refused("refused: " + std::string(in.name) + " of a level other than the block's own frame is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        }
        std::string p = c.fresh();
        c.line("(let " + p + " (ptr unsigned_char) (offset %3 " + num(kV() * static_cast<long long>(x[1])) + "))");
        if (in.op == mrb::OP_GETUPVAR) c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + p + ")");
        else c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0]) + ")");
        break;
      }
      case mrb::OP_ARGARY: {
        // ARGARY a b: the arguments of a zsuper (`super` with no arguments), as vm.c builds them: R[a] = the array of the
        // parameters, R[a+1] = the keyword hash when the method has keyword parameters (kd), and then the block. m1 counts
        // the required and the optional parameters (codegen puts both in it), r is the rest and m2 the post parameters: the
        // array is the m1 values, the elements of the rest (when it holds an array), then the m2 values. The values are the
        // parameters' current values: in a method, its registers 1..; in a block that a method makes directly (level 1, the
        // method's frame is %3) or a block of such a block (level 2, the home %4), the method's registers, which the block
        // shares. The keyword hash and the block are the method's R(len+1) and R(len+2) (R(len+1), the block, without
        // keywords), where its prologue leaves them.
        const unsigned m1 = (x[1] >> 11) & 0x3f, r = (x[1] >> 10) & 1, m2 = (x[1] >> 5) & 0x1f, kd = (x[1] >> 4) & 1,
                       lv = x[1] & 0xf;
        // a zsuper in a define_method body (or a block in it) is CRuby's RuntimeError, raised where the arguments are made
        if (dm_body != nullptr) {
          c.line("(eval (call void &\"mrbbc_dm_zsuper\"))");
          break;
        }
        // The method is read at level 1 from a block that a method makes (its frame is %3) and at level 2 from a block that a
        // block of a method makes (its frame is %4, the home): vm.c's uvenv(lv-1) is the method's env in both.
        if (kind != Kind::Method && (kind != Kind::Block || sh.block_method.count(&irep) == 0)) {
          // outside a method: vm.c's ARGARY raises like SUPER does, at run time
          c.line("(eval (call void &\"mrbbc_no_super\"))");
          break;
        }
        const bool in_method = kind == Kind::Method && lv == 0;
        const bool in_block = kind == Kind::Block && lv == 1 && sh.depth.at(&irep) == 1 && sh.method_blocks.count(&irep) != 0;
        const bool in_block2 = kind == Kind::Block && lv == 2 && sh.depth.at(&irep) == 2 && sh.block_method.count(&irep) != 0;
        // the counts must be the method's parameters
        const bool plain = in_method || in_block || in_block2;
        const Params mp = plain ? params_of(in_method ? irep : *sh.block_method.at(&irep)) : Params();
        if (!plain || static_cast<long>(m1) != mp.req + mp.opt || static_cast<long>(r) != (mp.rest != 0 ? 1 : 0) ||
            static_cast<long>(m2) != mp.post || static_cast<long>(kd) != (mp.kd != 0 ? 1 : 0)) {
          throw Refused("refused: ARGARY other than the parameters of a method (or of a block that a method makes) is not "
                        "lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // the register i of the method whose parameters are read
        auto param = [&](unsigned i) -> std::string {
          if (in_method) return c.reg(i);
          std::string p = c.fresh();
          c.line("(let " + p + " (ptr unsigned_char) (offset " + (in_block ? "%3" : "%4") + " " +
                 num(kV() * static_cast<long long>(i)) + "))");
          return p;
        };
        c.line("(eval (call void &\"mrbbc_ary_new\" " + c.reg(x[0]) + " (const long " + num(m1 + m2) + ")))");
        for (unsigned i = 1; i <= m1; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + param(i) + "))");
        }
        if (r != 0) {
          // the rest's elements (vm.c copies them only when it holds an array)
          c.line("(eval (call void &\"mrbbc_ary_cat_array\" " + c.reg(x[0]) + " " + param(m1 + 1) + "))");
        }
        for (unsigned i = 0; i < m2; ++i) {
          c.line("(eval (call void &\"mrbbc_ary_push\" " + c.reg(x[0]) + " " + param(m1 + r + 1 + i) + "))");
        }
        const unsigned after = m1 + r + m2 + 1;  // the keyword hash, or the block
        c.line("(copy " + vsize() + " " + c.reg(x[0] + 1) + " " + param(after) + ")");
        if (kd != 0) c.line("(copy " + vsize() + " " + c.reg(x[0] + 2) + " " + param(after + 1) + ")");
        break;
      }
      case mrb::OP_SUPER: {
        // SUPER a b: R[a] = the method of the superclass of the class the current method is defined in (mrbbc_find_super),
        // called on self R(0). b = n | k<<4: the arguments are R[a+1..a+n] and the block R[a+n+1] (nil or the block; the
        // SUPER takes the block from that register, as vm.c does). n = 15 is the zsuper of a method with parameters: the
        // array of ARGARY is in R[a+1] (its elements are the method's arity many) and the block in R[a+2].
        // in a block, the method is the one the block is made in (its owner is the superclass's start); a block of the main
        // program or a class body has no method
        if (dm_body != nullptr) {
          // in a define_method body (or a block in it): the superclass method of the defined method's name, from the class
          // define_method defined it on (mrbbc_dm_super finds the call of the body by its frame), called through the program's
          // dispatcher with the keyword flag
          const unsigned n = x[1] & 0x0f, k = x[1] >> 4;
          // mrbc compiles a zsuper where no method of parameters encloses it (a class body's block, a method of none) as
          // super() is (codegen.c's NODE_ZSUPER with ainfo 0): CRuby raises for the one and calls for the other
          auto bm = sh.block_method.find(&irep);
          const Params mp = bm != sh.block_method.end() ? params_of(*bm->second) : Params();
          if (n == 0 && k == 0 && mp.len() + mp.kd == 0) {
            throw Refused("refused: SUPER of no arguments in a define_method body (super or super(), which the bytecode does "
                          "not tell apart here) is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const unsigned blk = block_reg(x[0], n, k);
          const std::string id = c.fresh(), neg = c.fresh();
          c.line("(let " + id + " int (call int &\"mrbbc_dm_super\" " + c.reg(0) + " " + dm_frame(c, sh, irep, dm_body) + " " +
                 ca.argc + " " + ca.kw + "))");
          sh.user_call_kw = true;
          c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
          const std::string dst = c.reg(x[0]), bv = c.reg(blk);
          c.line("(if " + neg + " (then (eval (call void &\"mrbbc_super_nil\" " + dst + "))) (else (eval (call void "
                 "&\"mrbbc_user_call_kw\" " + id + " " + dst + " " + ca.argv + " " + bv + " " + ca.argc + " " + ca.kw + "))))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        const mrb::Irep *home = kind == Kind::Method ? &irep : nullptr;
        if (kind == Kind::Block) {
          auto it = sh.block_method.find(&irep);
          if (it != sh.block_method.end()) home = it->second;
        }
        if (home == nullptr) {
          // outside a method (the main program, a class body, or a block of one) mruby's SUPER raises at run time
          c.line("(eval (call void &\"mrbbc_no_super\"))");
          break;
        }
        // n = 15 is a splat: the arguments are the elements of the array in R[a+1]. A zsuper's ARGARY made that array (the
        // method's parameters, in order), so both take the same path. k = 15 is a splat of keyword arguments (a `**h`).
        const unsigned n = x[1] & 0x0f, k = x[1] >> 4;
        const std::string name = sh.method_names.at(home);
        const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
        // the block is after the arguments and the keyword pairs
        const unsigned blk = block_reg(x[0], n, k);
        // the superclass method's number, or -1 for the builtin initialize (BasicObject#initialize, which gives nil)
        const std::string id = c.fresh();
        c.line("(let " + id + " int (call int &\"mrbbc_find_super\" " + c.reg(0) + " (const int " +
               num(number_of(sh.method_ids, *home, "method")) + ") @\"" + symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw +
               " " + (kind == Kind::Block ? std::string("%4") : std::string("$\"frame\"")) + "))");
        emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, c.reg(blk), ca.argc, ca.kw);
        // a module: the superclass's method may be another module's (or a native one), which the runtime's dispatch runs
        if (g_module_mode) emit_native_call(c, id, c.reg(x[0]), ca.argv, c.reg(blk), ca.argc, ca.kw, k);
        const std::string neg = c.fresh();
        c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
        // -1: the builtin initialize (nil), or a builtin of a Data or Struct the lookup chose (mrbbc_super_builtin runs it)
        c.line("(if " + neg + " (then (eval (call void &\"mrbbc_super_builtin\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc +
               " " + ca.kw + "))))");
        emit_block_site(c, c.reg(x[0]), in.pc + in.len);
        break;
      }
      case mrb::OP_SSEND0:
      case mrb::OP_SSEND:
      case mrb::OP_SSENDB: {
        // R[a] = self.Syms[b](R[a+1] .. R[a+n]) with self = R[0] and c = n | k<<4 (SSEND0 has no arguments); SSENDB has
        // the block in R[a+n+1]. The arguments go to a vector of their own (self first), so the method's function reads
        // them from one array. The method is found on self's class, then on Object (mrbbc_find).
        const bool has_c = in.op != mrb::OP_SSEND0;
        const unsigned n = has_c ? (x[2] & 0x0f) : 0;
        const unsigned k = has_c ? (x[2] >> 4) : 0;
        const std::string name = method_name(x[1]);
        emit_gem_guard(c, c.reg(0), name);
        // a self call of a name the program does not define is lowered without a lookup of the program's methods (a
        // builtin), unless it takes the run-time accessors' dispatch below (which clears this): its name goes in sh.shadow
        struct ShadowName {
          Shared &sh;
          const std::string &name;
          bool on;
          ~ShadowName() {
            if (on) sh.shadow.insert(name);
          }
        } shadow_name{sh, name, sh.defined.count(name) == 0};
        // class_eval { } and the others on self (Shared::eval_sites), and members, with and to_h of a program that defines
        // none of them (a Data's, or a Struct's: mrbbc_data_members, mrbbc_data_with, mrbbc_ary_to_h): the receiver's call
        // with self copied into R[a]
        if (sh.defined.count(name) == 0 &&
            ((in.op == mrb::OP_SSENDB && sh.eval_sites.count({&irep, in.pc}) != 0) ||
             (in.op != mrb::OP_SSENDB && n == 0 && k == 0 && (name == "members" || name == "to_h")) ||
             (in.op != mrb::OP_SSENDB && name == "with" && n != 15 && k != 15))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB);
          break;
        }
        // singleton_class whose value is only an alias_method's receiver (singleton_alias_site): R[a] is self
        if (name == "singleton_class" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0 &&
            sh.singleton_class_sites.count({&irep, in.pc}) != 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          shadow_name.on = false;
          break;
        }
        if (in.op == mrb::OP_SSENDB && kind == Kind::Method && pr.blk && blk_holds.count(block_reg(x[0], n, k)) != 0) {
          // h(&b) with self as the receiver: the block parameter is passed on (see OP_SENDB)
          c.line("(copy " + vsize() + " " + c.reg(block_reg(x[0], n, k)) + " %2)");
        }
        // Native module functions are also called without an explicit receiver from Ruby methods of the module. A native
        // print or puts (Serial.print of the Arduino binding) is reached with a receiver only: a self call of the name stays
        // Kernel#print or puts (below) unless the program defines it.
        if (sh.native_names.count(name) != 0 &&
            !((name == "puts" || name == "print" || name == "warn") && sh.defined.count(name) == 0)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SSENDB, SendMode::kSelf);
          break;
        }
        // block_given? is the Kernel method that reads the frame's block: the frame's own block, or none at the top level
        // defined?(@@x) is __defined_cvar_scope.class_variable_defined?(:@@x): the scope is self (see GETCV)
        if (name == "__defined_cvar_scope" && in.op == mrb::OP_SSEND0 && sh.defined.count(name) == 0) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          break;
        }
        if (name == "block_given?" && n == 0 && in.op != mrb::OP_SSENDB && sh.defined.count(name) == 0) {
          if (kind == Kind::Main || kind == Kind::Class) {
            store_tag(c, c.reg(x[0]), kTagFalse);
          } else if (kind == Kind::Method) {
            c.line("(eval (call void &\"mrbbc_blk_given\" " + c.reg(x[0]) + " %2))");
          } else {
            // in a block: the block of the method its chain of blocks starts in (vm.c reads the method's env), which the
            // method's ENTER copied to its block slot in its frame, the block's home (%4); none for a block of the main
            // program or a class body. A define_method body's own (CRuby's is the method it was made in, the lowering
            // refuses it), and a strict lambda's (it keeps no frame of its creator), are refused.
            auto it = sh.block_method.find(&irep);
            for (const mrb::Irep *b = &irep; b != nullptr;) {
              if (sh.lambda_bodies.count(b) != 0 && sh.dm_bodies.count(b) == 0 && lambda_is_strict(*b)) refuse_method(name, "in a lambda is not lowered yet");
              auto cr = sh.creator.find(b);
              b = cr == sh.creator.end() || sh.block_ids.count(cr->second) == 0 ? nullptr : cr->second;
            }
            if (it == sh.block_method.end()) {
              store_tag(c, c.reg(x[0]), kTagFalse);
            } else {
              const std::string p = c.fresh();
              c.line("(let " + p + " (ptr unsigned_char) (offset %4 " + num(kV() * params_of(*it->second).block_slot()) + "))");
              c.line("(eval (call void &\"mrbbc_blk_given\" " + c.reg(x[0]) + " " + p + "))");
            }
          }
          break;
        }
        // define_method(name) { ... } and define_singleton_method on self (a program that defines neither; lower_define_method).
        // In a `class << obj` body and its blocks (self is the object) define_method makes singleton methods of the object;
        // define_singleton_method there would make them on the singleton class, which the lowering does not make. A class body
        // gives its visibility; a block of one gives public (CRuby takes the body's), refused when the body has a bare
        // private, protected or module_function.
        if ((name == "define_method" || name == "define_singleton_method") && sh.defined.count(name) == 0 && k == 0) {
          const bool literal_blk = in.op == mrb::OP_SSENDB && n == 1, value = in.op != mrb::OP_SSENDB && n == 2;
          if (!literal_blk && !value) refuse_method(name, "with these arguments is not lowered yet");
          const bool sc = sclass_home(sh, irep, kind) != nullptr;
          if (sc && name == "define_singleton_method") refuse_method(name, "in a class << body is not lowered yet");
          // define_singleton_method always makes a public method (CRuby ignores the default visibility for it)
          std::string vis = kind == Kind::Class && name == "define_method" ? "$\"visibility\"" : "(const long 0)";
          // in a class block, its own default visibility; in a block in one, public when the class block has no bare
          // private, protected or module_function (refused otherwise)
          const mrb::Irep *cblock = nullptr;
          for (const mrb::Irep *b = &irep; kind == Kind::Block && b != nullptr && sh.block_ids.count(b) != 0;) {
            if (sh.class_blocks.count(b) != 0) {
              cblock = b;
              break;
            }
            auto cr = sh.creator.find(b);
            b = cr == sh.creator.end() ? nullptr : cr->second;
          }
          if (cblock == &irep && name == "define_method") {
            vis = "$\"visibility\"";
          } else if (cblock != nullptr && name == "define_method") {
            for (const mrb::Insn &b : mrb::decode_iseq(*cblock)) {
              if (b.op != mrb::OP_SSEND0) continue;
              const std::string v = sym_at(*cblock, b.args[1], b.pc);
              if ((v == "private" || v == "protected" || v == "module_function") && sh.defined.count(v) == 0)
                refuse_method(name, "in a block of a Class.new block with a bare " + v + " is not lowered yet");
            }
          } else if (kind == Kind::Block && name == "define_method") {
            // the class body's default visibility when it made the block chain this call is in (CRuby's define_method takes
            // it): the last bare private, protected, public or module_function before that BLOCK, when the body runs
            // straight to it (no jump before it, and no backward jump); otherwise refused when the body has one of those
            const mrb::Irep *top = &irep;
            while (sh.creator.count(top) != 0 && sh.block_ids.count(sh.creator.at(top)) != 0) top = sh.creator.at(top);
            auto own = sh.creator.find(top);
            if (own != sh.creator.end() && sh.class_ids.count(own->second) != 0) {
              const std::vector<mrb::Insn> body = mrb::decode_iseq(*own->second);
              std::size_t made = SIZE_MAX;
              bool jumps = false;
              for (const mrb::Insn &b : body) {
                if (b.op == mrb::OP_BLOCK && &child_at(*own->second, b.args[1], b.pc) == top) made = b.pc;
                if (is_jump_op(b.op)) {
                  const std::uint32_t off = (b.op == mrb::OP_JMP || b.op == mrb::OP_JMPUW) ? b.args.at(0) : b.args.at(1);
                  if (jump_target(b, s16(off)) <= b.pc || b.pc < made) jumps = true;
                }
              }
              long mode = 0;
              for (const mrb::Insn &b : body) {
                if ((b.op == mrb::OP_SSEND0 || (b.op == mrb::OP_SSEND && b.args[2] == 0))) {
                  const std::string v = sym_at(*own->second, b.args[1], b.pc);
                  if ((v != "private" && v != "protected" && v != "module_function" && v != "public") || sh.defined.count(v) != 0) continue;
                  if (jumps && v != "public")
                    refuse_method(name, "in a block of a class body with a bare " + v + " and jumps is not lowered yet");
                  if (b.pc < made) mode = v == "private" ? 1 : v == "protected" ? 2 : v == "module_function" ? 3 : 0;
                }
              }
              if (mode != 0) {
                const std::string slot = "dmvis" + std::to_string(in.pc);
                c.add_slot(slot, kV());
                store_int_const(c, "$\"" + slot + "\"", mode);
                vis = "$\"" + slot + "\"";
              }
            }
          }
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_define_method(c, sh, in, name, x[0], n, literal_blk, name == "define_singleton_method" || sc, vis);
          shadow_name.on = false;
          break;
        }
        // proc { ... } of a program that does not define proc: the literal block, as it is (a block; a return in it leaves its
        // home, as a block's does). A break in its body is refused (CRuby's LocalJumpError, which the lowering does not make).
        if (name == "proc" && in.op == mrb::OP_SSENDB && n == 0 && k == 0 && sh.defined.count(name) == 0) {
          const unsigned breg = block_reg(x[0], n, k);
          const std::size_t prev = before(insns, idx);
          if (prev >= insns.size() || insns[prev].op != mrb::OP_BLOCK || insns[prev].args[0] != breg)
            refuse_method(name, "with a block that is not a literal is not lowered yet");
          for (const mrb::Insn &b : mrb::decode_iseq(child_at(irep, insns[prev].args[1], insns[prev].pc))) {
            if (b.op == mrb::OP_BREAK) refuse_method(name, "with a break in its body is not lowered yet");
          }
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(breg) + ")");
          break;
        }
        // private, public or protected with no arguments in a `class << obj` body (sclass_call): the default visibility of the
        // singleton defs and accessors that follow, which is the body's visibility slot (the mode they take). The call is nil
        // (CRuby's value; the pinned mruby gives the singleton class, which the lowering does not make).
        if (sh.sclass_bodies.count(&irep) != 0 && (name == "private" || name == "public" || name == "protected") && n == 0 &&
            k == 0 && in.op != mrb::OP_SSENDB && sh.defined.count(name) == 0) {
          store_int_const(c, "$\"visibility\"", name == "private" ? 1 : name == "protected" ? 2 : 0);
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        // alias_method of two literal names in a `class << obj` body (sclass_call): an alias among the singleton methods of
        // self, the object (mrbbc_alias_singleton). The value is the new name's Symbol (CRuby's; the pinned mruby gives the
        // singleton class, which the lowering does not make).
        if (sh.sclass_bodies.count(&irep) != 0 && name == "alias_method" && kind == Kind::Class) {
          std::size_t first = idx;
          std::string fresh, old;
          if (sclass_call(sh, irep, insns, idx, first) && alias_method_names(irep, insns, idx, fresh, old)) {
            c.line("(eval (call void &\"mrbbc_alias_singleton\" " + c.reg(0) + " @\"" + symbol_data(sh, fresh) + "\" @\"" +
                   symbol_data(sh, old) + "\"))");
            c.line("(eval (call void &\"" + sym_fn("mrbbc_sym") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, fresh) + "))");
            break;
          }
        }
        // private_constant(names...) of a class or module body (not a `class << obj` one): the named constants of self become
        // private (mrbbc_private_constant; CRuby's, the pinned mruby has none). The value is self.
        if (name == "private_constant" && kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0 &&
            sh.defined.count(name) == 0 && k == 0 && n != 15 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "pconstargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_private_constant\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                 "))");
          break;
        }
        if ((name == "private" || name == "public" || name == "protected") && k == 0 && n != 15) {
          const bool scope = kind == Kind::Main || kind == Kind::Class || (kind == Kind::Block && sh.class_blocks.count(&irep) != 0);
          if (n == 0 && !scope && sh.defined.count(name) == 0)
            refuse_method(name, "without names outside the main program, a class body or a Class.new block is not lowered yet");
          const CallArgs ca = emit_call_args(c, "visibility_argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const std::string mode = scope ? "$\"visibility\"" : "(const long 0)";
          const int visibility = name == "private" ? 1 : name == "protected" ? 2 : 0;
          if (sh.defined.count(name) != 0) {
            const std::string id = c.fresh(), neg = c.fresh();
            c.line("(let " + id + " int (call int &\"mrbbc_find_any\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
            const std::string blk = in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "vis_nil" + std::to_string(in.pc));
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw);
            emit_unwind_check(c);
            c.line("(let " + neg + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + neg + " (then");
          }
          c.line("(eval (call void &\"mrbbc_visibility\" " + c.reg(x[0]) + " " + ca.argv + " " + mode + " " + ca.argv + " " + ca.argc + " (const int " + num(visibility) + ")))");
          if (sh.defined.count(name) != 0) c.line("))");
          break;
        }
        // attr_reader, attr_writer and attr_accessor of literal symbols in a class body (attr_names): each accessor is a
        // method of its own (lower_accessor), defined on self as a def is; the call's value is nil, as mruby's
        // In a `class << obj` body they are singleton accessors of self, with the body's visibility (see sclass_call).
        auto attr = kind == Kind::Class ? sh.attr_sites.find({&irep, in.pc}) : sh.attr_sites.end();
        if (attr != sh.attr_sites.end()) {
          const bool singleton = sh.sclass_bodies.count(&irep) != 0;
          // two or more accessors: one table call (def_table), as a run of defs
          std::vector<DefRow> rows;
          for (const auto &m : attr->second) {
            const long arity = std::get<2>(m) ? 1 : 0;
            rows.push_back({std::get<0>(m), std::get<1>(m), arity, arity, 2});
          }
          bool fits = rows.size() >= 2;
          for (const DefRow &r : rows) fits = fits && def_row_fits(r);
          if (fits) {
            c.line("(eval (call void &\"mrbbc_def_table\" " + c.reg(0) + " " + def_table(sh, rows) + " $\"visibility\" (const int " +
                   (singleton ? "1" : "0") + ")))");
            store_tag(c, c.reg(x[0]), kTagNil);
            break;
          }
          for (const auto &m : attr->second) {
            const std::string arity = std::get<2>(m) ? "1" : "0";
            if (singleton) {
              c.line("(eval (call void &\"mrbbc_def_singleton_mode\" " + c.reg(0) + " @\"" + symbol_data(sh, std::get<0>(m)) + "\" (const int " +
                     num(std::get<1>(m)) + ") (const long " + arity + ") (const long " + arity + ") (const int 2) $\"visibility\"))");
              continue;
            }
            // the body's visibility (private, public or protected, as set before the call), as a def of the body has
            c.line("(eval (call void &\"" + sym_fn("mrbbc_def_in_mode") + "\" " + c.reg(0) + " " + sym_arg(sh, std::get<0>(m)) + " (const int " +
                   num(std::get<1>(m)) + ") (const long " + arity + ") (const long " + arity + ") (const int 2) $\"visibility\"))");
          }
          store_tag(c, c.reg(x[0]), kTagNil);
          break;
        }
        // attr_reader, attr_writer and attr_accessor of names known at run time (dyn_attr_site): mrbbc_attr_dyn defines each
        // accessor on self with the run-time reader's or writer's number, in a class body with the body's visibility (public
        // in a block). The call's value is nil.
        if (sh.defined.count(name) == 0 && dyn_attr_site(sh, irep, kind, insns, idx)) {
          const int which = name == "attr_reader" ? 0 : name == "attr_writer" ? 1 : 2;
          if ((which != 1 && sh.dyn_reader < 0) || (which != 0 && sh.dyn_writer < 0))
            throw std::runtime_error("malformed: a run-time accessor without its body (pc " + std::to_string(in.pc) + ")");
          const CallArgs ca = emit_call_args(c, "attrargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const std::string mode = kind == Kind::Class ? "$\"visibility\"" : "(const long 0)";
          c.line("(eval (call void &\"mrbbc_attr_dyn\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(which) + ") (const int " + num(sh.dyn_reader) + ") (const int " + num(sh.dyn_writer) +
                 ") " + mode + " @\"mrbbc_dyn_shadow\"))");
          shadow_name.on = false;
          break;
        }
        // The reflection methods of self (self.class, self.frozen?, self.is_a?(C) and the others) when the program defines
        // none of the name: the builtin of self, as an explicit receiver's call (see lower_send). self is the main object at
        // the top level (an Object), so the same calls answer there.
        int code = 0, which = 0;
        const bool self_zero = n == 0 && (name == "class" || name == "frozen?" || name == "freeze" || name == "nil?" ||
                                              name == "empty?" || name == "to_sym" || name == "intern" || name == "ord" ||
                                              name == "object_id") && zero_arg_method(name, code);
        const bool self_one = n == 1 && reflection_method(name, which);
        const bool reflect_self = sh.defined.count(name) == 0 && in.op != mrb::OP_SSENDB && k == 0;
        if (reflect_self && (self_zero || self_one)) {
          if (self_zero) {
            c.line("(eval (call void &\"mrbbc_send0\" " + c.reg(x[0]) + " " + c.reg(0) + " (const int " + num(code) + ")))");
          } else if (name == "respond_to?") {
            // CRuby's answer: false for a private or protected method (mrbbc_respond_to)
            c.line("(eval (call void &\"mrbbc_respond_to\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + " " +
                   c.reg(0) + " (const long 1)))");
            emit_unwind_check(c);
          } else {
            c.line("(eval (call void &\"mrbbc_reflect\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) +
                   " (const int " + num(which) + ")))");
            emit_unwind_check(c);
          }
          break;
        }
        // The main object's to_s and inspect are singleton methods of it (mruby defines them to give "main"), so they are
        // "main" whatever the program defines at the top level (a top-level def is an Object method, which main does not use).
        if (kind == Kind::Main && n == 0 && k == 0 && (name == "to_s" || name == "inspect") && in.op != mrb::OP_SSENDB) {
          const std::string item = "mrbbc_str" + std::to_string(sh.serial++);
          add_data(sh, item, "main");
          c.line("(eval (call void &\"mrbbc_str_new\" " + c.reg(x[0]) + " @\"" + item + "\" (const long 4)))");
          break;
        }
        // A receiver's print/puts overrides Kernel output only on that receiver; once $stdout is set to a program value,
        // they dispatch to its puts/print (a program method: the unwind check follows).
        if ((name == "puts" || name == "print" || name == "warn") && k == 0 && n <= 14 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          const bool dispatch = sh.defined.count(name) != 0;
          if (dispatch) {
            const std::string id = c.fresh();
            if (g_no_ic) {
              c.line("(let " + id + " int (call int &\"mrbbc_find_any\" " + c.reg(0) + " @\"" +
                     symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
            } else {
              c.line("(let " + id + " int (call int &\"mrbbc_find_ic\" (const int 2) " + c.reg(0) + " @\"" +
                     symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + " " + send_ic(sh) + "))");
            }
            emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, nil_block(c, "outnil" + std::to_string(in.pc)), ca.argc, ca.kw);
            emit_unwind_check(c);
            const std::string missing = c.fresh();
            c.line("(let " + missing + " bool (lt.s int " + id + " (const int 0)))");
            c.line("(if " + missing + " (then");
          }
          const char *fn = name == "puts" ? "mrbbc_puts" : name == "warn" ? "mrbbc_warn" : "mrbbc_kernel_print";
          c.line("(eval (call void &\"" + std::string(fn) + "\" " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          store_tag(c, c.reg(x[0]), kTagNil);
          if (dispatch) c.line("))");
          break;
        }
        // catch(tag) { } and catch { |tag| } and throw(tag[, value]) of a program that defines neither (mrbbc_catch,
        // mrbbc_throw): the catch runs its block in a protected region that takes the throw of its tag
        if (name == "catch" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op == mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_catch\" " + c.reg(x[0]) + " " + c.reg(n == 1 ? x[0] + 1 : x[0]) + " (const long " +
                 num(n) + ") " + c.reg(block_reg(x[0], n, k)) + "))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        if (name == "throw" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_throw\" " + c.reg(x[0] + 1) + " (const long " + num(n) + ") " +
                 c.reg(n == 2 ? x[0] + 2 : x[0] + 1) + "))");
          break;
        }
        // Kernel#rand and srand of a program that defines neither (mrbbc_random: CRuby's MT19937 default generator)
        if ((name == "rand" || name == "srand") && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_random\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(n ? x[0] + 1 : x[0]) +
                 " (const long " + num(n) + ") " + c.reg(0) + " " + c.reg(0) + " (const int " +
                 num(name == "rand" ? kRndKernelRand : kRndKernelSrand) + ")))");
          break;
        }
        // caller and caller_locations of a program that defines neither (mrbbc_core_extra: the runtime's one stand-in frame)
        if ((name == "caller" || name == "caller_locations") && sh.defined.count(name) == 0 && k == 0 && n <= 2 &&
            in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_core_extra\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(0) + " " +
                 c.reg(n ? x[0] + 1 : x[0]) + " (const long " + num(n) + ") (const int " +
                 num(name == "caller" ? kCxCaller : kCxCallerLocations) + ")))");
          break;
        }
        // raise(..., cause: value) of a program that does not define raise (mrbbc_raise_cause): the one keyword pair is the
        // key and value registers after the positional arguments
        // (the key a literal :cause: the nearest write of its register before the call is a LOADSYM of it)
        auto cause_key = [&]() {
          const unsigned reg = x[0] + n + 1;
          for (std::size_t j = idx; j-- > 0;) {
            const mrb::Insn &w = insns[j];
            if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
            if (w.args[0] != reg) continue;
            return w.op == mrb::OP_LOADSYM && sym_at(irep, w.args.at(1), w.pc) == "cause";
          }
          return false;
        };
        if ((name == "raise" || name == "fail") && sh.defined.count(name) == 0 && k == 1 && n <= 2 && in.op != mrb::OP_SSENDB &&
            cause_key()) {
          const std::string first = n >= 1 ? c.reg(x[0] + 1) : c.reg(x[0]);
          const std::string second = n == 2 ? c.reg(x[0] + 2) : c.reg(x[0]);
          c.line("(eval (call void &\"mrbbc_raise_cause\" " + first + " (const long " + num(n) + ") " + second + " " +
                 c.reg(x[0] + n + 1) + " " + c.reg(x[0] + n + 2) + "))");
          break;
        }
        // raise and fail of a self call the program does not define: an uncaught exception, which always leaves the
        // program (no rescue is lowered yet, so the call never returns). 0-2 positional arguments, no keywords, splat
        // or block (mrbbc_raise_call): a String raises RuntimeError with its bytes, a class raises "exception object
        // expected" (no program class can be an exception), and any other first argument is a TypeError.
        if ((name == "raise" || name == "fail") && sh.defined.count(name) == 0) {
          if (k != 0) refuse_method(name, "with keyword arguments is not lowered yet");
          if (n == 15) refuse_method(name, "with a splat of arguments is not lowered yet");
          if (in.op == mrb::OP_SSENDB) refuse_method(name, "with a block is not lowered yet");
          if (n > 2) refuse_method(name, "with more than two arguments is not lowered yet");
          if (n == 0 && in.pc >= unknown_rt) {
            refuse_method(name, "in a rescue clause whose end is not known is not lowered yet");
          }
          if (n == 0 && ensure_errinfo_unknown(in.pc)) {
            refuse_method(name, "with no arguments in an ensure clause of a function with several ensures is not lowered yet");
          }
          if (n == 0 && rescue && clause_end != 0 && in.pc >= rt && in.pc < clause_end && xclause_at(in.pc) == nullptr) {
            // a bare raise in a rescue clause re-raises the rescued error (rerr, the error mrbbc_protect recorded); with two
            // regions the clause's region clears rerr when it starts, and rsave holds the error (the region function has its
            // address, word errw of the record, see the region functions)
            if (two && here != &reg2) refuse_method(name, "in a rescue clause of a rescue inside an ensure, outside its handlers, is not lowered yet");
            // mixed mode: rsave is the extra regions' error record too (ntok), which a rescue in the clause overwrites
            if (two && mixed && std::any_of(regions.begin(), regions.end(), [&](const Region *x) {
                  return !x->rec.empty() && x->begin >= reg2.begin && x->end <= reg2.end;
                })) {
              refuse_method(name, "in a rescue clause of a rescue inside an ensure, with another rescue in the clause, is not lowered yet");
            }
            c.line("(eval (call void &\"mrbbc_reraise\" $\"" + std::string(two ? "rsave" : "rerr") + "\"))");
            break;
          }
          const std::string first = n >= 1 ? c.reg(x[0] + 1) : c.reg(x[0]);
          const std::string second = n == 2 ? c.reg(x[0] + 2) : c.reg(x[0]);
          c.line("(eval (call void &\"mrbbc_raise_call\" " + first + " (const long " + num(n) + ") " + second + "))");
          break;
        }
        // equal? of a self call the program does not define: identity, which holds for the main object too (unlike the
        // builtins above, this one also runs at the top level)
        if (name == "equal?" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // alias_method, module_function and private_class_method of a self call the program does not define, in the main
        // program or a class body (a metaprogramming declaration on self's class or module): the names go in a vector of
        // their own, self first (as a call's does). alias_method takes exactly two, module_function any number (none is a
        // no-op, as mruby leaves the mode unimplemented), private_class_method at least one.
        int meta_which = 0;
        if (sh.defined.count(name) == 0 && metadef_method(name, meta_which)) {
          // in a method or a block the declaration acts on self's class or module as well (mrbbc_metadef: NoMethodError for
          // any other self); a bare module_function there (a mode of the scope) is refused
          // (a class block has a mode of its own, as a class body has)
          const bool cblock = kind == Kind::Block && sh.class_blocks.count(&irep) != 0;
          if (kind != Kind::Main && kind != Kind::Class && !cblock && name == "module_function" && n == 0)
            refuse_method(name, "without names outside the main program, a class body or a class block is not lowered yet");
          if (k != 0) refuse_method(name, "with keyword arguments is not lowered yet");
          if (n == 15) refuse_method(name, "with a splat of arguments is not lowered yet");
          if (in.op == mrb::OP_SSENDB) refuse_method(name, "with a block is not lowered yet");
          if ((name == "alias_method" && n != 2) || (name == "private_class_method" && n < 1))
            refuse_method(name, "with the wrong number of arguments is not lowered yet");
          const CallArgs ca = emit_call_args(c, "metaargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_metadef\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(meta_which) + ")))");
          // a bare module_function in a module body: the defs after it are module functions too (CRuby's mode; the
          // pinned mruby leaves the mode unimplemented), until a private or public with no names changes the mode
          if (name == "module_function" && n == 0 && ((kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) || cblock))
            store_int_const(c, "$\"visibility\"", 3);
          break;
        }
        // tap, then, yield_self and loop of a self call the program does not define run on any self, including the
        // main object (unlike the builtins above, these run at the top level too)
        const bool self_blk = in.op == mrb::OP_SSENDB;
        if (sh.defined.count(name) == 0 && k == 0 && n == 0 &&
            ((name == "tap") || (self_blk && (name == "then" || name == "yield_self" || name == "loop" || name == "instance_eval")))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk);
          break;
        }
        // instance_exec(args, &blk) of self: the block with self as self (mrbbc_instance_exec); class_eval(&blk) and the others
        // of self with a block that is not a class block (mrbbc_eval_blk_val)
        if (sh.defined.count(name) == 0 && (k == 0 || name == "instance_exec") && self_blk &&
            (name == "instance_exec" || ((name == "class_exec" || name == "module_exec") ||
                                         ((name == "class_eval" || name == "module_eval") && n == 0)))) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, self_blk);
          break;
        }
        // a send of the family, an instance variable or const_get builtin, or a one-argument String builtin, on self:
        // an explicit call with self copied into the receiver's register (the register itself is the call's result, and
        // no argument)
        // lambda { ... } of a program that does not define lambda: the block, as it is (its arguments are checked as a block's)
        if (name == "lambda" && in.op == mrb::OP_SSENDB && n == 0 && k == 0 && sh.defined.count(name) == 0) {
          // A return in the lambda's body (or in a block within it) leaves the lambda, not its creator: the closure is
          // marked (mrbbc_lambda_returns) so that the yield that runs it takes the return of its home as its value. That
          // needs the literal block (a BLOCK just before the call); a break in the body itself is refused.
          const unsigned breg = block_reg(x[0], n, k);
          const std::size_t prev = before(insns, idx);
          const mrb::Insn *blk_in = prev < insns.size() ? &insns[prev] : nullptr;
          const mrb::Irep *lam = blk_in && blk_in->op == mrb::OP_BLOCK && blk_in->args[0] == breg
                                     ? &child_at(irep, blk_in->args[1], blk_in->pc) : nullptr;
          const bool returns = lam ? subtree_has(*lam, [](const mrb::Insn &i) { return i.op == mrb::OP_RETURN_BLK; }) : true;
          if (lam) {
            for (const mrb::Insn &b : mrb::decode_iseq(*lam)) {
              if (b.op == mrb::OP_BREAK)
                throw Refused("refused: a break in the body of lambda { } is not lowered yet (pc " + std::to_string(in.pc) + ")");
            }
          } else if (returns) {
            throw Refused("refused: lambda with a block that is not a literal is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          if (returns) {
            c.line("(eval (call void &\"mrbbc_lambda_returns\" " + c.reg(x[0]) + " " + c.reg(breg) + "))");
          } else {
            c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(breg) + ")");
          }
          break;
        }
        // Kernel#format and sprintf(fmt, *args) of a program that defines neither (mrbbc_format_argv: argv[1] is the format)
        if ((name == "format" || name == "sprintf") && sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "fargv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, 0);
          c.line("(eval (call void &\"mrbbc_format_argv\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // method(name) of a program that does not define method: a Method of self (mrbbc_method_new)
        if (name == "method" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_method_new\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        // to_enum(:m, args).each { ... } (enum_each_site) of a program that defines neither: the each calls m with its block
        // (mrbbc_enum_each), so its value is m's, as CRuby's; the to_enum keeps its arguments in a slot for it
        if ((name == "to_enum" || name == "enum_for") && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && k == 0 && n <= 14) {
          if (const std::size_t e = enum_each_site(insns, irep, idx)) {
            const CallArgs ca = emit_call_args(c, "eargv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
            sh.enum_each[{&irep, insns[e].pc}] = {ca.argv, ca.argc};
            break;
          }
        }
        if ((name == "to_enum" || name == "enum_for") && sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 &&
            k == 0 && n <= 14 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // Kernel#` (backticks and %x()), system and spawn of a program that defines none of them (mrbbc_process_send, the
        // libuv runtime's child processes): their arguments are Strings (no program code runs), the keywords are options
        if (sh.defined.count(name) == 0 && in.op != mrb::OP_SSENDB &&
            ((name == "`" && n == 1 && k == 0) || ((name == "system" || name == "spawn") && n >= 1))) {
          const CallArgs ca = emit_call_args(c, "pargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_process_send\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " + ca.kw +
                 " @\"" + symbol_data(sh, name) + "\"))");
          break;
        }
        // exit / exit(status) of a program that does not define exit: mrbbc_exit ends the process at once (or, under
        // mrbbc_run_status, the run)
        if (name == "exit" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_exit\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + "))");
          break;
        }
        if (name == "abort" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_abort\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + " (const long " +
                 num(n) + ")))");
          break;
        }
        // exit! / exit!(status) of a program that does not define exit!: mrbbc_exit_bang (the status defaults to 1)
        if (name == "exit!" && sh.defined.count(name) == 0 && k == 0 && n <= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_exit_bang\" " + c.reg(x[0]) + " " + c.reg(n == 0 ? 0 : x[0] + 1) + " (const long " +
                 num(n) + ")))");
          break;
        }
        // Kernel#Float of one argument (mrbbc_kernel_float): a number, or a String read strictly
        if (name == "Float" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_float\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#Array of one argument (mrbbc_kernel_array): nil, an Array, a Hash, a Range or any other value as an Array
        if (name == "Array" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_array\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#sleep of a time (mrbbc_kernel_sleep); sleep with no argument would sleep for ever (not lowered)
        if (name == "sleep" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_sleep\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#__dir__: directory of the enclosing file from the DBG table (nil when compiled without -g or from -e/-)
        if (name == "__dir__" && sh.defined.count(name) == 0 && k == 0 && n == 0 && in.op != mrb::OP_SSENDB) {
          std::string fn;
          if (irep.has_dbg && !irep.dbg_files.empty()) {
            std::uint16_t idx = irep.dbg_files.front().name_idx;
            for (const auto &d : irep.dbg_files) {
              if (d.start_pos <= in.pc) idx = d.name_idx;
            }
            if (sh.dbg_filenames && idx < sh.dbg_filenames->size()) fn = (*sh.dbg_filenames)[idx];
          }
          if (fn.empty() || fn == "-" || fn == "(eval)" || fn == "(string)" || fn == "-e") {
            store_tag(c, c.reg(x[0]), kTagNil);
          } else {
            c.line("(eval (call void &\"mrbbc_kernel_dir\" " + c.reg(x[0]) + " @\"" + symbol_data(sh, fn) +
                   "\" (const long " + num(static_cast<long>(fn.size())) + ")))");
          }
          break;
        }
        // Kernel#Complex of one or two numbers (mrbbc_kernel_complex)
        if (name == "Complex" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_complex\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#URI of one argument (mrbbc_kernel_uri): a URI itself, or a String parsed (CRuby's uri library)
        if (name == "URI" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_uri\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#Integer of one or two arguments (a String with an optional base, or a number): mrbbc_kernel_integer
        if (name == "Integer" && sh.defined.count(name) == 0 && k == 0 && (n == 1 || n == 2) && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_kernel_integer\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Integer(value[, base], exception: flag) and Float(value, exception: flag) (mrbbc_kernel_conv_kw: the one keyword
        // pair is checked at run time, CRuby's ArgumentErrors for another key or a flag that is not true or false)
        if (((name == "Integer" && (n == 1 || n == 2)) || (name == "Float" && n == 1)) && sh.defined.count(name) == 0 &&
            k == 1 && in.op != mrb::OP_SSENDB) {
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, 0);
          c.line("(eval (call void &\"mrbbc_kernel_conv_kw\" " + c.reg(x[0]) + " " + ca.argv + " " + ca.argc + " " +
                 c.reg(x[0] + n + 1) + " " + c.reg(x[0] + n + 2) + " (const int " + num(name == "Integer" ? 0 : 1) + ")))");
          break;
        }
        // respond_to?(name, include_all) of self, a name the program does not define (mrbbc_respond_to, as an explicit
        // receiver's; the main object's too; respond_to?(name) is a reflection method of self, above)
        if (name == "respond_to?" && sh.defined.count(name) == 0 && k == 0 && n == 2 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_respond_to\" " + c.reg(x[0]) + " " + c.reg(0) + " " + c.reg(x[0] + 1) + " " +
                 c.reg(x[0] + 2) + " (const long 2)))");
          emit_unwind_check(c);
          break;
        }
        // Kernel#putc(c) of a program that does not define putc: the character to the standard output (mrbbc_kernel_putc)
        if (name == "putc" && sh.defined.count(name) == 0 && k == 0 && n == 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_kernel_putc\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        // Kernel#hash of self, a name the program does not define: the explicit call's Object#hash (the hash Hash keys and
        // eql? use; a Struct's or a Data's of its members)
        if (name == "hash" && sh.defined.count(name) == 0 && k == 0 && n == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        // include and extend of modules (mrbbc_include): the modules go in a vector of their own, self first (a splat too); the
        // value is self. include puts them in the method lookup of self's instances (a class or module body, or the main
        // program's Object), extend in self's singleton.
        if ((name == "include" || name == "extend") && sh.defined.count(name) == 0 && k == 0 && n >= 1 &&
            in.op != mrb::OP_SSENDB) {
          // in a `class << obj` body self is obj, while the include would be of its singleton class (not lowered)
          if (sh.sclass_bodies.count(&irep) != 0) refuse_method(name, "in a singleton class body is not lowered yet");
          const CallArgs ca = emit_call_args(c, "incargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_include\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc +
                 " (const int " + num(name == "include" ? 0 : 1) + ")))");
          break;
        }
        // prepend of modules in a class or module body (mrbbc_prepend): the modules go in a vector of their own, self first (a
        // splat too); the value is self. A module's prepended hook is not called, so a program that defines one is refused.
        if (name == "prepend" && sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          if (sh.sclass_bodies.count(&irep) != 0) refuse_method(name, "in a singleton class body is not lowered yet");
          if (sh.defined.count("prepended") != 0) refuse_method(name, "of a program that defines a prepended hook is not lowered yet");
          const CallArgs ca = emit_call_args(c, "preargv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
          c.line("(eval (call void &\"mrbbc_prepend\" " + c.reg(x[0]) + " " + c.reg(0) + " " + ca.argv + " " + ca.argc + "))");
          break;
        }
        // Kernel#require and require_relative of a program that defines neither: a closed program has every source it runs
        // compiled in, so a load is a no-op whose value is false (the feature is loaded already, or, when the program does
        // not have it, the constants it would define are NameErrors where they are read). The name must be a String
        // (mrbbc_require: TypeError otherwise, as CRuby's).
        if ((name == "require" || name == "require_relative") && sh.defined.count(name) == 0 && k == 0 && n == 1 &&
            in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_require\" " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        // Kernel#eval(string[, binding[, file[, line]]]) of a program that does not define eval: a closed world compiles no
        // code at run time, so the call raises NotImplementedError when it runs (TypeError for a source that is not a
        // String), as class_eval of a String does (mrbbc_eval_string). Its paths that never run compile.
        if (((name == "eval" && n <= 4) || ((name == "class_eval" || name == "module_eval" || name == "instance_eval") && n == 1)) &&
            sh.defined.count(name) == 0 && k == 0 && n >= 1 && in.op != mrb::OP_SSENDB) {
          c.line("(eval (call void &\"mrbbc_eval_string\" " + c.reg(0) + " @\"" + symbol_data(sh, name) + "\" " +
                 c.reg(x[0] + 1) + "))");
          break;
        }
        // A method (or a block of one) of a reopened core class (`class Integer; def [](i) (self >> i) & 1 end end`): a self
        // call of a name the program does not define is the core method of self, an explicit call on self (lower_send
        // lowers it or refuses it as for any receiver)
        if (sh.defined.count(name) == 0 && kind != Kind::Main && kind != Kind::Class && n != 15 &&
            core_class_scope(sh, irep)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          SendMode mode = SendMode::kDirect;
          if (send_family(name, mode)) {
            lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, self_blk);
          } else {
            lower_send(c, sh, in, name, x[0], n, k, self_blk);
          }
          break;
        }
        // new(...) of self, a name the program does not define: Class#new of self (a class method's `new(list, repeat: true)`)
        // as an explicit call on self, keywords and a splat included. For a self that is not a class, mrbbc_alloc raises the
        // NoMethodError.
        if (name == "new" && sh.defined.count(name) == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false);
          break;
        }
        SendMode family_mode = SendMode::kDirect;
        if (sh.defined.count(name) == 0 && kind != Kind::Main && (k == 0 || send_family(name, family_mode)) &&
            self_builtin(name, n)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          SendMode mode = SendMode::kDirect;
          if (send_family(name, mode)) {
            lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, self_blk);
          } else {
            lower_send(c, sh, in, name, x[0], n, k, self_blk);
          }
          break;
        }
        // a name the program defines nowhere, that a run-time accessor may answer (attr_* of names known at run time):
        // self's lookup (mrbbc_find) finds the accessor, and with none the call is a NoMethodError
        // a name the program defines nowhere, in a program with a method_missing: self's lookup (send's), and
        // method_missing(:name, *args) when nothing answers (lower_send's self call)
        if (sh.defined.count(name) == 0 && method_missing_call(sh, k, in.op == mrb::OP_SSENDB) &&
            !dyn_attr_call(sh, name, n, k, false) && !object_method(name) && !mruby_builtin_name(name)) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        if (sh.defined.count(name) == 0) {
          if (!dyn_attr_call(sh, name, n, k, in.op == mrb::OP_SSENDB) || object_method(name))
            refuse_method(name, "is not defined by the program (only the program's methods are lowered)");
          shadow_name.on = false;
        }
        // puts or print that the program defines on some class (a $stdout wrapper's): self's method of the name when it has
        // one (mrbbc_find_any), else Kernel's (lower_send's self call of puts, mrbbc_puts)
        if ((name == "puts" || name == "print") && k == 0 && in.op != mrb::OP_SSENDB) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
          lower_send(c, sh, in, name, x[0], n, k, false, SendMode::kSelf);
          break;
        }
        if (object_method(name)) refuse_method(name, "is an Object method, which a self call is not lowered for");
        const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(0), x[0], n, k);
        bool nb_unwind = false;
        // the block: the one the instruction passes (after the arguments), or nil
        if (g_shared_dispatch && g_no_ic) {
          sh.user_call_kw = true;
          sh.find_and_call = true;
          if (n != 15 && k != 15) {
            const int kw_v = k == 0 ? 0 : 1;
            const int meta = 8 | (kw_v << 4) | (static_cast<int>(n) << 6);
            if (in.op == mrb::OP_SSENDB) {
              sh.find_and_call_blk = true;
              c.line("(eval (call int &\"mrbbc_find_and_call_blk\" (const long " + std::to_string(meta) + ") " + c.reg(0) +
                     " " + c.reg(x[0]) + " " + ca.argv + " " + c.reg(block_reg(x[0], n, k)) + " @\"" +
                     symbol_data(sh, name) + "\"))");
            } else {
              sh.find_and_call_nb = true;
              // NB_UNWIND (see lower_send): the result is the unwind flag
              nb_unwind = !(c.kind == Kind::Main && !sh.top_return);
              const std::string call = "(call int &\"mrbbc_find_and_call_nb\" (const long " +
                                       std::to_string(meta | (nb_unwind ? 1 << 10 : 0)) + ") " + c.reg(0) + " " +
                                       c.reg(x[0]) + " " + ca.argv + " @\"" + symbol_data(sh, name) + "\")";
              if (nb_unwind) {
                const std::string r = c.fresh(), p = c.fresh();
                c.line("(let " + r + " int " + call + ")");
                c.line("(let " + p + " bool (ne int " + r + " (const int 0)))");
                emit_unwind_exit(c, p);
              } else {
                c.line("(eval " + call + ")");
              }
            }
          } else {
            const std::string blk =
                in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "nil" + std::to_string(in.pc));
            c.line("(eval (call int &\"mrbbc_find_and_call\" (const long 8) " + c.reg(0) + " " + c.reg(x[0]) + " " +
                   ca.argv + " " + blk + " @\"" + symbol_data(sh, name) + "\" " + ca.argc + " " + ca.kw + "))");
          }
        } else {
          const std::string id = c.fresh();
          const std::string blk =
              in.op == mrb::OP_SSENDB ? c.reg(block_reg(x[0], n, k)) : nil_block(c, "nil" + std::to_string(in.pc));
          if (g_no_ic) {
            c.line("(let " + id + " int (call int &\"mrbbc_find\" " + c.reg(0) + " @\"" + symbol_data(sh, name) +
                   "\" " + ca.argc + " " + ca.kw + "))");
          } else {
            emit_find_ic(c, id, c.reg(0), "@\"" + symbol_data(sh, name) + "\"", ca.argc, ca.kw, send_ic(sh), 0);
          }
          // the values of a multi_ret method destructured right after (mret_site): spread tells whether the method gave
          // them in R[a] .. R[a+n-1]; any other value is destructured there by mrbbc_aref_spread
          std::set<int> mret_ids;
          const unsigned nv = mret_site(idx, name, mret_ids);
          const std::string spread = nv != 0 ? c.fresh() : std::string();
          if (nv != 0) c.line("(let " + spread + " bool (const bool 0))");
          // literal array arguments not made (vargs_sites): the branches ask for them as values or make them
          const auto vcall = vsites.calls.find(idx);
          vtaken = vcall != vsites.calls.end();
          esc_send_hook(c, id, name, x[0], n);
          stk_send_hook(c, id, name, x[0], n, ca.argv);
          const bool shared_handled =
              emit_method_branches(c, sh, name, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw, nv != 0 ? &mret_ids : nullptr,
                                   spread, vtaken ? &vcall->second : nullptr);
          // a module: self's method of the name may be another module's (a subclass's override defined later)
          if (g_module_mode && !shared_handled) emit_native_call(c, id, c.reg(x[0]), ca.argv, blk, ca.argc, ca.kw, k);
          if (nv != 0) {
            emit_unwind_check(c);
            c.line("(if " + spread + " (then) (else (eval (call void &\"mrbbc_aref_spread\" " + c.reg(x[0]) + " (const long " +
                   num(nv) + ")))))");
            for (unsigned q = 0; q < nv; ++q) mret_arefs[insns[idx + 1 + q].pc] = x[0] + q;
            break;
          }
        }
        if (in.op == mrb::OP_SSENDB) {
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
        } else if (!nb_unwind) {
          emit_unwind_check(c);
        }
        break;
      }
      case mrb::OP_SEND0:
      case mrb::OP_SEND:
      case mrb::OP_SENDB: {
        // R[a] = R[a].Syms[b](R[a+1] .. R[a+n], then k keyword pairs) with c = n | k<<4; SENDB has the block after them. See
        // lower_send.
        const bool has_c = in.op != mrb::OP_SEND0;
        const unsigned n = has_c ? (x[2] & 0x0f) : 0;
        const unsigned k = has_c ? (x[2] >> 4) : 0;
        const std::string name = method_name(x[1]);
        emit_gem_guard(c, c.reg(x[0]), name);
        // to_enum(:m, args).each { ... } (Shared::enum_each): m of the to_enum's receiver with the block (mrbbc_enum_each)
        {
          auto ee = sh.enum_each.find({&irep, in.pc});
          if (ee != sh.enum_each.end()) {
            c.line("(eval (call void &\"mrbbc_enum_each\" " + c.reg(x[0]) + " " + ee->second.first + " " + ee->second.second +
                   " " + c.reg(block_reg(x[0], 0, 0)) + "))");
            emit_block_site(c, c.reg(x[0]), in.pc + in.len);
            break;
          }
        }
        // b.call(args) on the block parameter (block_param_unread): a yield of the block, as BLKCALL, through mrbbc_call_block;
        // recv.call(args) for a name the program does not define: a lambda or block value is called (mrbbc_call_any), and any
        // other receiver is NoMethodError (no value of the subset has a call of its own)
        const bool blk_call = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && k == 0 && name == "call" && blk_holds.count(x[0]) != 0;
        const bool any_call = (in.op == mrb::OP_SEND || in.op == mrb::OP_SEND0) && k == 0 && name == "call" && sh.defined.count(name) == 0;
        if ((blk_call || any_call) && n == 15) {
          // a splat of arguments (`d.call(*args)`): the vector the runtime builds of the Array's elements
          sh.shadow.insert(name);
          const CallArgs ca = emit_call_args(c, "argv" + std::to_string(in.pc), c.reg(x[0]), x[0], n, k);
          c.line("(eval (call void &\"" + std::string(blk_call ? "mrbbc_call_block" : "mrbbc_call_any") + "\" " + c.reg(x[0]) + " " +
                 c.reg(x[0]) + " " + ca.argv + " " + ca.argc + "))");
          emit_unwind_check(c);
          break;
        }
        if (blk_call && n != 15 && pblk_direct(c, in.pc, x[0], n, true)) break;  // (a second entry's b.call, pblk_direct)
        if (blk_call || any_call) {
          sh.shadow.insert(name);
          const std::string argv = "argv" + std::to_string(in.pc);
          c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
          for (unsigned i = 1; i <= n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
          }
          c.line("(eval (call void &\"" + std::string(blk_call ? "mrbbc_call_block" : "mrbbc_call_any") + "\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv +
                 "\" (const long " + num(n) + ")))");
          emit_unwind_check(c);
          break;
        }
        // recv.call(args) { ... } for a name the program does not define: the block value is yielded and handed the block, its
        // &b parameter (mrbbc_call_any_blk); a break out of that block ends this call
        if (in.op == mrb::OP_SENDB && k == 0 && n <= 14 && name == "call" && sh.defined.count(name) == 0) {
          sh.shadow.insert(name);
          const std::string argv = "argv" + std::to_string(in.pc);
          c.add_slot(argv, kV() * (static_cast<std::size_t>(n) + 1));
          for (unsigned i = 1; i <= n; ++i) {
            const std::string p = c.fresh();
            c.line("(let " + p + " (ptr unsigned_char) (offset $\"" + argv + "\" " + num(kV() * i) + "))");
            c.line("(copy " + vsize() + " " + p + " " + c.reg(x[0] + i) + ")");
          }
          c.line("(eval (call void &\"mrbbc_call_any_blk\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " $\"" + argv + "\" (const long " +
                 num(n) + ") " + c.reg(block_reg(x[0], n, k)) + "))");
          emit_block_site(c, c.reg(x[0]), in.pc + in.len);
          break;
        }
        // the class variable test of defined?(@@x): the scope in R[a] (its receiver), the Symbol in R[a+1]
        if (name == "class_variable_defined?" && in.op == mrb::OP_SEND && n == 1 && k == 0 && sh.defined.count(name) == 0) {
          sh.shadow.insert(name);
          c.line("(eval (call void &\"mrbbc_cvar_defined\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + "))");
          break;
        }
        // A blockless map, each, select, filter, reject, filter_map or flat_map is an Enumerator in CRuby. Where the next call
        // on it is with_index(offset) or each_with_index with a block (`xs.map.with_index { |x, i| }`), the two are one loop
        // (mrbbc_with_index, at the with_index's site): the blockless call emits nothing, its register keeps the receiver. Only
        // the block literal and loads of other registers may come between, with no jump landing there. Any other use of the
        // blockless call is refused, as before.
        if ((in.op == mrb::OP_SEND0 || (in.op == mrb::OP_SEND && n == 0)) && k == 0 && sh.defined.count(name) == 0) {
          const int wk = name == "map" ? kWiMap : name == "each" ? kWiEach : (name == "select" || name == "filter") ? kWiSelect :
                         name == "reject" ? kWiReject : name == "filter_map" ? kWiFilterMap : name == "flat_map" ? kWiFlatMap : -1;
          std::size_t fused = SIZE_MAX;
          for (std::size_t j = idx + 1; wk >= 0 && j < insns.size() && j <= idx + 8; ++j) {
            const mrb::Insn &nx = insns[j];
            if (nx.args.empty()) break;
            if (nx.op == mrb::OP_BLOCK || is_load_or_move(nx.op)) {
              if (nx.args[0] == x[0]) break;
              continue;
            }
            if (nx.op == mrb::OP_SENDB && nx.args.size() >= 3 && nx.args[0] == x[0]) {
              const std::string nn = method_name(nx.args[1]);
              const unsigned nn_n = nx.args[2] & 0x0f, nn_k = nx.args[2] >> 4;
              if (nn_k == 0 && ((nn == "with_index" && nn_n <= 1) || (nn == "each_with_index" && nn_n == 0)) &&
                  sh.defined.count(nn) == 0)
                fused = j;
            }
            break;
          }
          if (fused != SIZE_MAX) {
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[fused].pc) fused = SIZE_MAX;
            }
          }
          if (fused != SIZE_MAX) {
            sh.shadow.insert(name);
            sh.with_index_sites[{&irep, insns[fused].pc}] = wk;
            break;
          }
        }
        // A blockless each_char is an Enumerator in CRuby; it is lowered only where the next call consumes it (all?, map or
        // select of the same register, the chains of the native worlds). Any other use is refused, not approximated. A
        // blockless each_with_index or with_index (no offset) right after it, whose Enumerator the next instruction makes a
        // Hash of with to_h (`KEYS.each_char.with_index.to_h`), consumes it too: the three are the [char, index] pairs
        // and their Hash (char_index_sites, enum_pairs).
// A blockless Integer#times or String#each_byte whose Enumerator the next send on the same register consumes (map,
// each, select, each_slice, ... with a block, or to_a): the Array of its values, 0...n or the bytes (kMTimesAry,
// kMBytes), as each_char's approximation is. Any other use is refused.
if ((name == "times" || name == "each_byte") && in.op == mrb::OP_SEND0 && n == 0 && k == 0 && sh.defined.count(name) == 0) {
  bool consumed = false;
  for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 4; ++j) {
    const mrb::Insn &nx = insns[j];
    if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_MOVE || nx.op == mrb::OP_LOADSYM || nx.op == mrb::OP_SYMBOL ||
        nx.op == mrb::OP_LOADINEG || (nx.op >= mrb::OP_LOADI__1 && nx.op <= mrb::OP_LOADI_7) ||
        nx.op == mrb::OP_LOADI8 || nx.op == mrb::OP_LOADI16)
      continue;
    if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
        nx.args[0] == x[0]) {
      const std::string nn = method_name(nx.args[1]);
      static const std::set<std::string> consumers = {"map", "each", "select", "filter_map", "flat_map", "each_slice",
                                                      "each_with_index", "to_a", "sum", "reject", "collect"};
      consumed = consumers.count(nn) != 0 && sh.defined.count(nn) == 0 && (nn == "to_a" || nx.op == mrb::OP_SENDB);
    }
    break;
  }
  // a times no consumer here takes goes on to the times check below (all?, any?, find, inject, ...), which lowers or refuses it
  if (!consumed && name == "each_byte") refuse_method(name, "without a block is not lowered unless map, each, select, ... consumes it (pc " + std::to_string(in.pc) + ")");
  if (consumed) {
    lower_send(c, sh, in, name == "times" ? "__times_ary" : "bytes", x[0], n, k, false, SendMode::kDirect);
    break;
  }
}
        if ((name == "each_char" || name == "each_line") && in.op == mrb::OP_SEND0 && n == 0 && k == 0 &&
            sh.defined.count(name) == 0) {
          bool consumed = false;
          auto send0_on = [&](std::size_t j, const char *want) {
            return j < insns.size() && insns[j].op == mrb::OP_SEND0 && insns[j].args.size() >= 2 &&
                   insns[j].args[0] == x[0] && method_name(insns[j].args[1]) == want && sh.defined.count(want) == 0;
          };
          // or the block call right after (its BLOCK first) of the pairs: sum, map, each, ... (`each_char.with_index.sum { |c, i| }`)
          auto pairs_block_call = [&](std::size_t j) {
            static const std::set<std::string> consumers = {"map", "each", "select", "sum", "filter_map", "flat_map", "reject",
                                                            "all?", "any?", "count", "find", "each_with_object", "to_h"};
            return j + 1 < insns.size() && insns[j].op == mrb::OP_BLOCK && insns[j + 1].op == mrb::OP_SENDB &&
                   insns[j + 1].args[0] == x[0] && consumers.count(method_name(insns[j + 1].args[1])) != 0 &&
                   sh.defined.count(method_name(insns[j + 1].args[1])) == 0;
          };
          const bool pairs_to_h = send0_on(idx + 2, "to_h");
          if (name == "each_char" && (send0_on(idx + 1, "with_index") || send0_on(idx + 1, "each_with_index")) &&
              (pairs_to_h || pairs_block_call(idx + 2))) {
            const std::size_t last = pairs_to_h ? idx + 2 : idx + 3;
            bool landing = false;
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[last].pc) landing = true;
            }
            if (!landing) {
              consumed = true;
              if (method_name(insns[idx + 1].args[1]) == "with_index") sh.char_index_sites.insert({&irep, insns[idx + 1].pc});
            }
          }
          // the next send (past the block literal of an all? { } and any moves): its receiver must be this register
          for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 4 && !consumed; ++j) {
            const mrb::Insn &nx = insns[j];
            if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_MOVE || nx.op == mrb::OP_LOADSYM || nx.op == mrb::OP_SYMBOL) continue;
            if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
                nx.args[0] == x[0]) {
              const std::string nn = method_name(nx.args[1]);
              consumed = nn == "all?" || nn == "map" || nn == "select" ||
                         (name == "each_line" && (nn == "any?" || nn == "each" || nn == "find" || nn == "to_a"));
            }
            break;
          }
          if (!consumed) refuse_method(name, "without a block is not lowered unless all?, map or select consumes it (pc " + std::to_string(in.pc) + ")");
        }
        // A blockless Integer#times is an Enumerator in CRuby; it is lowered as the Array 0...n (times_plain) only where the
        // next call on the same register gives the same result on that Array (`n.times.all? { |i| }`, `n.times.map { }`,
        // `n.times.to_a`): only the block literal and loads into other registers may come between, with no jump landing
        // there. A call whose result is the receiver (each, each_with_index, each_slice) or that would see the Enumerator
        // itself is not one; any other use is refused, not approximated.
        if (name == "times" && (in.op == mrb::OP_SEND0 || in.op == mrb::OP_SEND) && n == 0 && k == 0 && sh.defined.count(name) == 0) {
          static const std::set<std::string> times_consumers = {
              "all?", "any?", "none?", "one?", "map", "collect", "flat_map", "filter_map", "select", "filter", "reject",
              "find", "detect", "find_index", "to_a", "entries", "sum", "count", "inject", "reduce", "each_with_object",
              "min_by", "max_by", "sort_by", "group_by", "partition", "take_while", "drop_while"};
          std::size_t user = SIZE_MAX;
          bool landing = false;
          for (std::size_t j = idx + 1; j < insns.size() && j <= idx + 8; ++j) {
            const mrb::Insn &nx = insns[j];
            if (nx.args.empty()) break;
            if (nx.op == mrb::OP_BLOCK || nx.op == mrb::OP_SYMBOL || nx.op == mrb::OP_ARRAY || nx.op == mrb::OP_ARRAY2 ||
                is_load_or_move(nx.op)) {
              // neither written nor copied (a MOVE from it, an Array literal of it): the Array must not outlive the call
              const std::uint32_t r = x[0];
              if (nx.args[0] == r || (nx.op == mrb::OP_MOVE && nx.args.size() >= 2 && nx.args[1] == r) ||
                  (nx.op == mrb::OP_ARRAY && nx.args.size() >= 2 && r >= nx.args[0] && r < nx.args[0] + nx.args[1]) ||
                  (nx.op == mrb::OP_ARRAY2 && nx.args.size() >= 3 && r >= nx.args[1] && r < nx.args[1] + nx.args[2]))
                break;
              continue;
            }
            if ((nx.op == mrb::OP_SEND0 || nx.op == mrb::OP_SEND || nx.op == mrb::OP_SENDB) && nx.args.size() >= 2 &&
                nx.args[0] == x[0] && (nx.op == mrb::OP_SEND0 || (nx.args.size() >= 3 && (nx.args[2] >> 4) == 0))) {
              const std::string nn = method_name(nx.args[1]);
              if (times_consumers.count(nn) != 0 && sh.defined.count(nn) == 0) user = j;
            }
            break;
          }
          if (user != SIZE_MAX) {
            for (const mrb::Insn &jmp : insns) {
              if (!is_jump_op(jmp.op)) continue;
              const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
              const std::size_t t = jump_target(jmp, s16(off));
              if (t > in.pc && t <= insns[user].pc) landing = true;
            }
          }
          if (user == SIZE_MAX || landing)
            refuse_method(name, "without a block is not lowered unless the next call (all?, map, select, to_a, ...) consumes it");
        }
        if (const auto it = iter_sites.find(in.pc); it != iter_sites.end()) {
          emit_iter_inline(c, sh, vrest_iter(c, vrest, it->second, in.pc), x[0], in.pc + in.len, [&] {
            emit_iter_closure(c, sh, it->second, block_reg(x[0], n, k));
            lower_send(c, sh, in, name, x[0], n, k, true, self_receiver(insns, idx, x[0]) ? SendMode::kSelf : SendMode::kDirect);
          });
          break;
        }
        SendMode mode = SendMode::kDirect;
        if (in.op == mrb::OP_SENDB && kind == Kind::Method && pr.blk && blk_holds.count(block_reg(x[0], n, k)) != 0) {
          // h(&b): the block parameter is passed on; the method's block (%2) is copied into the block register it names
          c.line("(copy " + vsize() + " " + c.reg(block_reg(x[0], n, k)) + " %2)");
        }
        if (send_family(name, mode) && sh.defined.count(name) == 0) {
          lower_send_family(c, sh, in, irep, insns, idx, mode, name, x[0], n, k, in.op == mrb::OP_SENDB);
        } else {
          const bool closed = in.op == mrb::OP_SENDB && name == "new" && (n == 0 || n == 1) && k == 0 &&
                              send_block_closed(irep, insns, idx, block_reg(x[0], n, k));
          vargs_send_begin(c, vsites, idx);  // a receiver's call with fused array arguments (vargs_sites)
          lower_send(c, sh, in, name, x[0], n, k, in.op == mrb::OP_SENDB,
                     self_receiver(insns, idx, x[0]) ? SendMode::kSelf : SendMode::kDirect, "", closed);
          vtaken = vargs_send_end(c);
        }
        break;
      }
      case mrb::OP_GETCV:
      case mrb::OP_SETCV: {
        // R[a] = @@Syms[b] (GETCV), or @@Syms[b] = R[a] (SETCV), with self (R(0)) as the scope (mrbbc_getcv, mrbbc_setcv)
        const std::string sym = "@\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\"";
        if (in.op == mrb::OP_GETCV) {
          c.line("(eval (call void &\"mrbbc_getcv\" " + c.reg(x[0]) + " " + c.reg(0) + " " + sym + "))");
        } else {
          c.line("(eval (call void &\"mrbbc_setcv\" " + c.reg(0) + " " + sym + " " + c.reg(x[0]) + "))");
        }
        break;
      }
      case mrb::OP_GETIV:
      case mrb::OP_SETIV: {
        // R[a] = self.@Syms[b] (GETIV), or self.@Syms[b] = R[a] (SETIV); self is R(0): the main object at the top level
        const std::string sym = "@\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\"";
        if (g_no_ic) {
          const std::string name = sym_arg(sh, sym_at(irep, x[1], in.pc));
          if (in.op == mrb::OP_GETIV) {
            c.line("(eval (call void &\"" + sym_fn("mrbbc_getiv") + "\" " + c.reg(x[0]) + " " + c.reg(0) + " " + name + "))");
          } else {
            c.line("(eval (call void &\"" + sym_fn("mrbbc_setiv") + "\" " + c.reg(0) + " " + name + " " + c.reg(x[0]) + "))");
          }
        } else {
          const std::string ic = ivar_ic(sh);
          if (in.op == mrb::OP_GETIV) {
            if (!emit_reader_getiv(c, ic, c.reg(x[0]), sym)) emit_getiv(c, ic, c.reg(x[0]), c.reg(0), sym, getiv_here);
          } else if (const auto u = unboxed.find(x[0]); u != unboxed.end()) {
            // an operator's unboxed result: the node keeps the double (Floats across calls)
            c.line("(if " + u->second.flag + " (then (eval (call void &\"mrbbc_setiv_flt\" " + c.reg(0) + " " + sym + " " +
                   u->second.d + " " + ic + "))) (else (eval (call void &\"mrbbc_setiv_ic\" " + c.reg(0) + " " + sym + " " +
                   c.reg(x[0]) + " " + ic + "))))");
            unboxed.erase(u);
          } else {
            emit_setiv(c, ic, c.reg(0), sym, c.reg(x[0]));
          }
        }
        break;
      }
      case mrb::OP_GETGV: {
        // R[a] = $Syms[b]: the program's globals (mrbbc_setglobal), or the host's standard streams and $0
        const std::string name = sym_at(irep, x[1], in.pc);
        if (name == "$!") {
          // the exception of the running rescue clause, nil outside one (see the errinfo notes at the clause's pops); a clause
          // whose pops are not tracked (two regions, an unknown end) and an ensure clause are refused; the clause of an extra
          // rescue (mixed mode) pushes and pops its own
          if (!single && !ensure_pops && (rescue || ensure) && in.pc >= rt && xclause_at(in.pc) == nullptr) {
            throw Refused("refused: $! in a rescue clause of a rescue inside an ensure, or in a block's ensure clause, is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
          if (in.pc >= unknown_rt) {
            throw Refused("refused: $! in a rescue clause whose end is not known is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          if (ensure_errinfo_unknown(in.pc)) {
            throw Refused("refused: $! in an ensure clause of a function with several ensures is not lowered yet (pc " + std::to_string(in.pc) + ")");
          }
          c.line("(eval (call void &\"mrbbc_errinfo_get\" " + c.reg(x[0]) + "))");
          break;
        }
        // $? is the status of the last child process the thread waited for (backticks, system, Process.wait), nil before
        // any and always without the host (mrbbc_child_status)
        if (name == "$?") {
          c.line("(eval (call void &\"mrbbc_child_status\" " + c.reg(x[0]) + "))");
          break;
        }
        // the last match's globals ($~ and $1..$9, $&, $`, $', $+; mrbbc_match_global)
        const int mg = name == "$~" ? kMgMatch : name == "$&" ? 0 : name == "$`" ? kMgPre : name == "$'" ? kMgPost :
                       name == "$+" ? kMgLastGroup : (name.size() == 2 && name[1] >= '1' && name[1] <= '9') ? name[1] - '0' : -10;
        if (mg != -10) {
          c.line("(eval (call void &\"mrbbc_match_global\" " + c.reg(x[0]) + " (const int " + num(mg) + ")))");
          break;
        }
        if (!plain_global(name) && name != "$stdin" && name != "$stdout" && name != "$stderr" && name != "$0" &&
            name != "$PROGRAM_NAME")
          throw Refused("refused: global '" + name + "' is not lowered yet (pc " + std::to_string(in.pc) + ")");
        c.line("(eval (call void &\"" + sym_fn("mrbbc_getglobal") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, name) + "))");
        break;
      }
      case mrb::OP_SETGV: {
        // $Syms[b] = R[a]: a program's global, or $stdin, $stdout and $stderr (a value of the program's in place of the
        // stream, mrbbc_getglobal); $0 and mruby's special globals are refused (plain_global)
        const std::string name = sym_at(irep, x[1], in.pc);
        if (!plain_global(name) && name != "$stdin" && name != "$stdout" && name != "$stderr") throw Refused("refused: global '" + name + "' is not lowered yet (pc " + std::to_string(in.pc) + ")");
        c.line("(eval (call void &\"mrbbc_setglobal\" @\"" + symbol_data(sh, name) + "\" " + c.reg(x[0]) + "))");
        break;
      }
      case mrb::OP_OCLASS:
        // R[a] = ::Object (the class a literal such as /re/ names its constant under)
        c.line("(eval (call void &\"mrbbc_object_class\" " + c.reg(x[0]) + "))");
        break;
      case mrb::OP_GETCONST: {
        // R[a] = the constant Syms[b]: read in the lexical scopes of the body (innermost first; mrbbc_getconst_lex), then as
        // mrbbc_getconst does for the top level
        const auto scope = sh.lexical.find(&irep);
        const std::string name = sym_arg(sh, sym_at(irep, x[1], in.pc));
        if (scope == sh.lexical.end() || scope->second.empty()) {
          c.line("(eval (call void &\"" + sym_fn("mrbbc_getconst") + "\" " + c.reg(x[0]) + " " + name + "))");
        } else {
          c.line("(eval (call void &\"" + sym_fn("mrbbc_getconst_lex") + "\" " + c.reg(x[0]) + " " + sym_arg(sh, scope->second) + " " + name + "))");
        }
        break;
      }
      case mrb::OP_GETMCNST:
        // R[a] = R[a]::Syms[b]: a constant of the class (or module) R[a] names, else a class of the full name (mrbbc_getmcnst)
        c.line("(eval (call void &\"" + sym_fn("mrbbc_getmcnst") + "\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " +
               sym_arg(sh, sym_at(irep, x[1], in.pc)) + "))");
        break;
      case mrb::OP_SETCONST: {
        // Syms[b] = R[a] in the class body (self is the class), or at the top level (the object's constants)
        if (kind == Kind::Main) {
          c.line("(eval (call void &\"mrbbc_setconst_object\" @\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " +
                 c.reg(x[0]) + "))");
        } else if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body of a class: a constant of the class's singleton class (self, R0, is the class)
          c.line("(eval (call void &\"mrbbc_setconst_singleton\" " + c.reg(0) + " @\"" +
                 symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class && sh.sclass_bodies.count(&irep) == 0) {
          c.line("(eval (call void &\"" + sym_fn("mrbbc_setconst") + "\" " + c.reg(0) + " " + sym_arg(sh, sym_at(irep, x[1], in.pc)) +
                 " " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class) {
          throw Refused("refused: SETCONST in the class << body of a value other than a class body's self is not lowered yet (pc " +
                        std::to_string(in.pc) + ")");
        } else if (kind == Kind::Block) {
          // in a block (a Class.new or class_eval block, an each in a class body): a constant of the block's lexical scope
          // (its cref), not of its self, as CRuby's; a block in a `class << obj` body is not lowered
          const auto scope = sh.lexical.find(&irep);
          if (scope == sh.lexical.end() || scope->second.empty()) {
            c.line("(eval (call void &\"mrbbc_setconst_object\" @\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " +
                   c.reg(x[0]) + "))");
          } else if (scope->second.find("<<") != std::string::npos) {
            throw Refused("refused: SETCONST in a block of a class << body is not lowered yet (pc " + std::to_string(in.pc) + ")");
          } else {
            c.line("(eval (call void &\"mrbbc_setconst_lex\" @\"" + symbol_data(sh, scope->second) + "\" @\"" +
                   symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(x[0]) + "))");
          }
        } else {
          throw Refused("refused: SETCONST in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      }
      case mrb::OP_MODULE: {
        // R[a] = the module Syms[b], under the same outer scope as a CLASS (its cbase R[a], else the body's class, else the top)
        if (kind != Kind::Main && kind != Kind::Class) {
          throw Refused("refused: MODULE in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string target = kind == Kind::Class ? c.reg(0) : c.reg(x[0]);
        if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body: a module of the singleton class (its self, R(0), is the class)
          const std::string nil = nil_block(c, "nilsup" + std::to_string(in.pc));
          c.line("(eval (call void &\"mrbbc_class_singleton\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + nil + " @\"" +
                 symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(0) + " (const long 1)))");
          break;
        }
        c.line("(eval (call void &\"mrbbc_module\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + target + "))");
        break;
      }
      case mrb::OP_CLASS: {
        // R[a] = the class Syms[b] with superclass R[a+1] (nil: Object). It is defined under the class its cbase R[a] names,
        // else under the class body's own class (self), else at the top level; an existing class of the name is reopened.
        if (kind != Kind::Main && kind != Kind::Class) {
          throw Refused("refused: CLASS in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        const std::string target = kind == Kind::Class ? c.reg(0) : c.reg(x[0]);
        if (kind == Kind::Class && sh.sclass_self.count(&irep) != 0) {
          // in a `class << self` body: a class of the singleton class (its self, R(0), is the class)
          c.line("(eval (call void &\"mrbbc_class_singleton\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) +
                 " @\"" + symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + c.reg(0) + " (const long 0)))");
          break;
        }
        c.line("(eval (call void &\"mrbbc_class\" " + c.reg(x[0]) + " " + c.reg(x[0]) + " " + c.reg(x[0] + 1) + " @\"" +
               symbol_data(sh, sym_at(irep, x[1], in.pc)) + "\" " + target + "))");
        break;
      }
      case mrb::OP_TCLASS:
        // R[a] = the class a method definition goes to: Object at the top level, the class body's own class in a class body
        if (kind == Kind::Main) {
          c.line("(eval (call void &\"mrbbc_object_class\" " + c.reg(x[0]) + "))");
        } else if (kind == Kind::Class) {
          c.line("(copy " + vsize() + " " + c.reg(x[0]) + " " + c.reg(0) + ")");
        } else {
          throw Refused("refused: TCLASS in a method or a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        break;
      case mrb::OP_SCLASS: {
        // class << R[a]: R[a] stays self, the body that the EXEC of R[a] runs next defines singleton methods of it
        // (sclass_bodies). Anything else that opens a singleton class is not lowered.
        // The SCLASS of a wide singleton def (wide_sdef) leaves R[a], the object, to its DEF.
        std::size_t m = idx + 1;
        if (m < insns.size() && ext_prefix(insns[m])) ++m;
        if (m < insns.size() && wide_sdef(insns, m)) break;
        if (idx + 1 >= insns.size() || insns[idx + 1].op != mrb::OP_EXEC || insns[idx + 1].args[0] != x[0]) {
          throw Refused("refused: SCLASS not followed by the EXEC of its body (pc " + std::to_string(in.pc) + ")");
        }
        break;
      }
      case mrb::OP_EXEC: {
        // R[a] = the class body Bx run with self R[a] (the function mrb_k<number>; its argument vector holds self)
        const mrb::Irep &body = child_at(irep, x[1], in.pc);
        const std::string argv = "argv" + std::to_string(in.pc);
        c.add_slot(argv, kV());
        c.line("(copy " + vsize() + " $\"" + argv + "\" " + c.reg(x[0]) + ")");
        const std::string nil = nil_block(c, "nil" + std::to_string(in.pc));
        c.line("(eval (call void &\"mrb_k" + std::to_string(number_of(sh.class_ids, body, "class")) + "\" " + c.reg(x[0]) +
               " $\"" + argv + "\" " + nil + "))");
        break;
      }
      case mrb::OP_BREAK:
        // a break out of a block: the call the block was passed to returns the value (mrbbc_break; home is the frame that
        // made the block, which is where that call is). The block returns at once.
        if (kind != Kind::Block) {
          throw Refused("refused: BREAK outside a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // a break in a lambda's own body leaves the lambda with the value, as its return does (vm.c, CRuby)
        if (sh.lambda_bodies.count(&irep) != 0) {
          emit_return(c, in.pc, c.reg(x[0]));
          break;
        }
        // in the ensure clause (past the region), the break overrides a pending exit, which is not held any more
        if (ensure && in.pc >= ens && &c == &hc) {
          const std::string rq = c.fresh();
          c.line("(let " + rq + " (ptr unsigned_char) (offset $\"retpend\" 0))");
          c.line("(store long " + rq + " (const long 0))");
        }
        emit_pops(c, pops(in.pc, SIZE_MAX));
        c.line("(eval (call void &\"mrbbc_break\" " + c.reg(x[0]) + " %3))");
        c.line("(return)");
        break;
      case mrb::OP_JMP:
      case mrb::OP_JMPUW:  // unwinds to the same place when the irep has no catch table (checked above), as JMP
        if (fret_fold_emit(c, fret_fold.jump(idx, oc.esc))) break;  // (flt_ret_wide)
        emit_pops(c, pops(in.pc, jump_target(in, s16(x[0]))));
        if (auto lv = live_nil.taken.find(in.pc); lv != live_nil.taken.end()) c.body << nil_stores(c, lv->second) << "\n";
        c.line("(goto " + jump_to(jump_target(in, s16(x[0]))) + ")");
        break;
      case mrb::OP_JMPIF:
      case mrb::OP_JMPNOT:
      case mrb::OP_JMPNIL: {
        // a conditional jump out of a rescue clause pops $! on its taken edge only
        const std::size_t tgt = jump_target(in, s16(x[1]));
        // Live roots: the taken edge clears the registers that die there (live_clears)
        std::string clear;
        if (auto lv = live_nil.taken.find(in.pc); lv != live_nil.taken.end()) clear = nil_stores(c, lv->second);
        if (fused_pc == in.pc && fused_ctx == &c) {
          // Fused: the comparison before set fused_var to the truth of R[a]
          fused_pc = SIZE_MAX;
          std::string taken;
          for (int i = 0, n = pops(in.pc, tgt); i < n; ++i) taken += " (eval (call void &\"mrbbc_errinfo_pop\"))";
          taken += clear + " (goto " + jump_to(tgt) + ")";
          if (in.op == mrb::OP_JMPIF) c.line("(if " + fused_var + " (then" + taken + "))");
          else c.line("(if " + fused_var + " (then) (else" + taken + "))");
          break;
        }
        const std::string cond = in.op == mrb::OP_JMPIF ? truthy(c, c.reg(x[0]))
                                 : in.op == mrb::OP_JMPNOT ? falsy(c, c.reg(x[0]))
                                                           : is_nil(c, c.reg(x[0]));
        if (const int n = pops(in.pc, tgt); n > 0) {
          // a conditional jump out of a rescue clause pops $! on its taken edge only
          std::string taken = "(then";
          for (int i = 0; i < n; ++i) taken += " (eval (call void &\"mrbbc_errinfo_pop\"))";
          c.line("(if " + cond + " " + taken + clear + "\n  (goto " + jump_to(tgt) + ")))");
        } else {
          c.line("(if " + cond + " (then" + clear + " (goto " + jump_to(tgt) + ")))");
        }
        break;
      }
      case mrb::OP_RETURN:
        // a block's RETURN is local to the block (next); the return out of a block is RETURN_BLK
        pvf_return(c, idx);  // (Float upvars)
        if (const auto u = unboxed.find(x[0]); u != unboxed.end() && !oc.fret.empty()) {
          emit_fret_give(c, oc.fret, c.reg(x[0]), u->second);  // (flt_ret)
          unboxed.erase(u);
        }
        emit_return(c, in.pc, c.reg(x[0]));
        break;
      case mrb::OP_RETURN_BLK:
        // vm.c's OP_RETURN_BLK takes NORMAL_RETURN for strict method procs. mrbc emits it for returns inside loops too.
        if (kind == Kind::Method) {
          emit_return(c, in.pc, c.reg(x[0]));
          break;
        }
        // a lambda's return leaves the lambda (a strict proc: vm.c's RETURN_BLK is a normal return there)
        if (kind == Kind::Block && sh.lambda_bodies.count(&irep) != 0) {
          emit_pops(c, pops(in.pc, SIZE_MAX));
          c.line("(copy " + vsize() + " %0 " + c.reg(x[0]) + ")");
          c.line("(return)");
          break;
        }
        // return from a block: the value becomes the pending return of the block's home (the method it was made in), and
        // this block returns; each call on the way passes it on (emit_unwind_check) until the home takes it
        if (kind != Kind::Block) {
          throw Refused("refused: RETURN_BLK outside a block is not lowered yet (pc " + std::to_string(in.pc) + ")");
        }
        // the block of `define_method(name) { }` (or define_singleton_method) is the body of the method it defines, whose
        // return it is: vm.c's RETURN_BLK of a strict proc, a return from this function as a lambda's
        {
          auto lit = sh.literal_block_of.find(&irep);
          if (lit != sh.literal_block_of.end() && lit->second != "lambda" && sh.defined.count(lit->second) == 0) {
            emit_return(c, in.pc, c.reg(x[0]));
            break;
          }
        }
        // A block in a define_method body (dm_body): the return leaves the method, whose mrbbc_dm_call takes it, as the
        // body's home is the block's (below, as for any home).
        // A block whose home is a class body otherwise: a class body is no frame a return can leave, so the return is CRuby's
        // LocalJumpError (`unexpected return`, raised where the return is, whenever the block runs) unless the block is, or is
        // in, the block of `lambda { }`, whose yield takes it (mrbbc_lambda_returns; below as for any home). A return in a block
        // within a define_method body or a `->` lambda leaves that body, which is not lowered yet. (The pinned mruby ends the
        // class body there instead.)
        if (sh.top_blocks.count(&irep) != 0 && sh.main_blocks.count(&irep) == 0 && dm_body == nullptr) {
          const mrb::Irep *b = &irep;
          std::string held;  // the nearest literal or lambda body the return is in: "lambda", "define_method", "->", or none
          while (b != nullptr && sh.block_ids.count(b) != 0) {
            auto lit = sh.literal_block_of.find(b);
            if (lit != sh.literal_block_of.end() && sh.defined.count(lit->second) == 0) { held = lit->second; break; }
            if (sh.lambda_bodies.count(b) != 0) { held = "->"; break; }
            auto cr = sh.creator.find(b);
            b = cr == sh.creator.end() ? nullptr : cr->second;
          }
          if (held.empty()) {
            c.line("(eval (call void &\"mrbbc_return_unexpected\"))");
            store_tag(c, "%0", kTagNil);
            c.line("(return)");
            break;
          }
          if (held != "lambda") {
            throw Refused("refused: a return from a block in the body of " + held + " in a class body is not lowered yet (pc " +
                          std::to_string(in.pc) + ")");
          }
        }
        // in the ensure clause (past the region), the return overrides a pending exit, which is not held any more
        if (ensure && in.pc >= ens && &c == &hc) {
          const std::string rq = c.fresh();
          c.line("(let " + rq + " (ptr unsigned_char) (offset $\"retpend\" 0))");
          c.line("(store long " + rq + " (const long 0))");
        }
        emit_pops(c, pops(in.pc, SIZE_MAX));
        c.line("(eval (call void &\"mrbbc_return_block\" " + c.reg(x[0]) + " %4))");
        c.line("(return)");
        break;
      case mrb::OP_RETSELF:
        // self is R(0) in every irep: the main object at the top level, the class in a class body
        emit_pops(c, pops(in.pc, SIZE_MAX));
        c.line("(copy " + vsize() + " %0 " + c.reg(0) + ")");
        c.line("(return)");
        break;
      case mrb::OP_RETNIL:
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagNil);
        c.line("(return)");
        break;
      case mrb::OP_RETFALSE:
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagFalse);
        c.line("(return)");
        break;
      case mrb::OP_RETTRUE:
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagTrue);
        c.line("(return)");
        break;
      case mrb::OP_STOP:
        // vm.c: STOP returns nil unless an exception is pending (none is in this subset)
        emit_pops(c, pops(in.pc, SIZE_MAX));
        store_tag(c, "%0", kTagNil);
        c.line("(return)");
        break;
      // The rescue handler: EXCEPT loads the error's class and RESCUE tests a listed class (in oc, or in the second region of a
      // rescue inside an ensure), and RAISEIF re-raises the unmatched error. In an ensure clause EXCEPT tests whether an error
      // is pending and RAISEIF re-raises it.
      case mrb::OP_EXCEPT:
      case mrb::OP_RESCUE:
      case mrb::OP_RAISEIF:
        if (!rescue && !nest) {
          throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
        }
        if (xclause_at(in.pc) != nullptr) {
          // mixed mode: the handler of an extra rescue, as nested mode's (its error record is ntok, see the region functions)
          if (in.op == mrb::OP_EXCEPT) {
            c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " " + ntok + "))");
            if (clause_starts_at(in.pc)) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          } else if (in.op == mrb::OP_RESCUE) {
            c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
          } else {
            c.line("(eval (call void &\"mrbbc_reraise\" " + ntok + "))");
          }
        } else if (ensure && in.pc >= ens) {
          if (in.op == mrb::OP_RESCUE || here != host) {
            throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
          }
          if (in.op == mrb::OP_EXCEPT && ensure_pops)
            c.line("(eval (call void &\"mrbbc_ensure_enter\" " + c.reg(x[0]) + " $\"rerr\"))");
          else if (in.op == mrb::OP_EXCEPT) c.line("(eval (call void &\"mrbbc_ensure_flag\" " + c.reg(x[0]) + " $\"rerr\"))");
          else c.line("(eval (call void &\"mrbbc_ensure_reraise\" " + c.reg(x[0]) + " $\"rerr\"))");
        } else if (const Region *er = ensure_at(in.pc); er != nullptr && in.op != mrb::OP_RESCUE) {
          // several_ensures: the clause is entered here when its body ended or left (R(a) nil, the exit pending in the status
          // of the region's record), or past this EXCEPT when it raised (emit_protect_nested). Its RAISEIF re-raises the
          // body's error, and otherwise takes the pending exit (emit_ensure_resume) or goes on.
          if (in.op == mrb::OP_EXCEPT) {
            store_tag(c, c.reg(x[0]), kTagNil);
          } else {
            c.line("(eval (call void &\"mrbbc_ensure_reraise\" " + c.reg(x[0]) + " $\"esave_" + er->tag + "\"))");
            c.line("(goto \"eq" + er->tag + "\")");
            c.body << "  (label \"ec" << er->tag << "\")\n";
          }
        } else if (nest) {
          // nested mode: the handler of a region is in its parent's function (or in the function), and it reads the shared
          // error record (the $"rerr" token is the region's errp there, see the region functions)
          if (in.op == mrb::OP_EXCEPT) {
            c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " $\"rerr\"))");
            // the clause's exception is $! from here on (its pops are on the edges that leave the clause, see pops)
            if (clause_starts_at(in.pc)) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          } else if (in.op == mrb::OP_RESCUE) {
            c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
          } else {
            c.line("(eval (call void &\"mrbbc_reraise\" $\"rerr\"))");
          }
        } else if (here != host) {
          if (!nest && !(two && here == &reg2 && in.op == mrb::OP_RESCUE)) {
            throw Refused("refused: " + std::string(in.name) + " outside a method's rescue handler (pc " + std::to_string(in.pc) + ")");
          }
          // R[b] = R[a] is a subclass of R[b] (R[a] is the class EXCEPT loaded)
          c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        } else if (in.op == mrb::OP_EXCEPT) {
          c.line("(eval (call void &\"mrbbc_rescue_class\" " + c.reg(x[0]) + " $\"rerr\"))");
          // the clause's exception is $! from here on (its pops are on the edges that leave the clause)
          if (single) c.line("(eval (call void &\"mrbbc_errinfo_push\" " + c.reg(x[0]) + "))");
          // the rescue clause's region clears rerr when it starts, so the error is kept for the unmatched case (RAISEIF)
          if (two) c.line("(eval (call void &\"mrbbc_copy_error\" $\"rsave\" $\"rerr\"))");
        } else if (in.op == mrb::OP_RESCUE) {
          // R[b] = R[a] is a subclass of R[b] (R[a] is the class EXCEPT loaded)
          c.line("(eval (call void &\"mrbbc_rescue_match\" " + c.reg(x[1]) + " " + c.reg(x[0]) + " " + c.reg(x[1]) + "))");
        } else if (two) {
          // the unmatched error: restored to rerr, the ensure clause runs with it pending (and re-raises it)
          if (in.pc != two_pcs.nomatch) throw Refused("refused: RAISEIF of a rescue clause (pc " + std::to_string(in.pc) + ")");
          c.line("(eval (call void &\"mrbbc_copy_error\" $\"rerr\" $\"rsave\"))");
          c.line("(goto " + lbl(ens) + ")");
        } else {
          c.line("(eval (call void &\"mrbbc_reraise\" $\"rerr\"))");
        }
        if (ensure && in.op == mrb::OP_RAISEIF && in.pc == ensure_raise) {
          emit_pending_exit(c);
          // with a host, the held jumps are taken here (the clause's exit may be the host's end, in its parent's code)
          if (host != nullptr && pend_leave != 0) pend_leave_check(c);
        }
        break;
      default:
        throw Refused("refused: opcode " + std::string(in.name) + " is not lowered yet (pc " + std::to_string(in.pc) +
                      ")");
    }
    if (!fnew_done.empty()) c.line("(label " + fnew_done + ")");
    emit_vargs_fallback(c, vsites, idx, vmark, vtaken);  // a fused call another path lowered (vargs_sites)
    pblk_fallback(c, vmark);  // and a site's call (pblk_sites)
    stk_post(c, in.pc, vmark);  // and a call that may be passed a stack object (stk_plan)
    if (oc.esc != nullptr && esc.post.count(idx) != 0) c.body << esc.post.at(idx);
    if (fret_here) {
      c.fret_name.clear();
      unboxed[x[0]] = emit_fret_got(c);
    }
    fret_fold_emit(c, fret_fold.fall(idx + 1, oc.esc));  // the RETURN this falls into (flt_ret_wide)
    if (idx == pvf_held_until) {  // (Float upvars)
      c.pvf_held.clear();
      pvf_held_until = SIZE_MAX;
    }
    if (idx == flt_rret) {  // the region's end gives its operator's result (flt_ret_region)
      if (const auto u = unboxed.find(x[0]); u != unboxed.end()) {
        emit_fret_give(c, flt_rfret, c.reg(x[0]), u->second);
        unboxed.erase(u);
      }
    }
    // the last instruction of a rescue clause that falls through leaves it: its pop (a jump or a return pops on its own edge)
    if (in.op != mrb::OP_JMP && in.op != mrb::OP_JMPUW && in.op != mrb::OP_RETURN && in.op != mrb::OP_RETURN_BLK &&
        in.op != mrb::OP_RETSELF && in.op != mrb::OP_RETNIL && in.op != mrb::OP_RETFALSE && in.op != mrb::OP_RETTRUE &&
        in.op != mrb::OP_STOP && in.op != mrb::OP_BREAK) {
      emit_pops(c, pops(in.pc, in.pc + in.len));
    }
    } catch (const Refused &e) {
      // in report mode the instruction's IR is dropped and the scan goes on (no IR is written then)
      if (g_report == nullptr) throw;
      refuse_or_record(fname, mname, e.what());
    }
  }
  if (vrest.on && vrest_step(insns.size()) != insns.size()) {
    throw std::runtime_error("malformed: the forwarding call of " + fname + " ends the body");
  }
  // Each region's end: the code past its last instruction falls out with status -1, and each exit is a trampoline that sets its
  // status (the pc + 2, or -1 for the region's end, which the outer function reads as the fall-through).
  auto finish_region = [&](Region &r) {
    Ctx &rc = *r.ctx;
    auto set_status = [&](long long status) {
      const std::string sp = rc.fresh();
      rc.line("(let " + sp + " (ptr unsigned_char) (offset " + kData + " 0))");
      rc.line("(store long " + sp + " (const long " + std::to_string(status) + "))");
    };
    flt_region_edge(rc, r.end);  // (flt_catch_mode: the code after the region reads the slots)
    set_status(-1);
    rc.line("(return)");
    for (std::size_t k : r.exits) {
      rc.body << "  (label \"x" << k << "\")\n";
      flt_region_edge(rc, k);
      set_status(k == r.end ? -1 : static_cast<long long>(k) + 2);
      rc.line("(return)");
    }
  };
  if (!nest && !mixed) for (Region *r : regions) finish_region(*r);

  // A jump to the end of the iseq returns; the ret slot keeps the nil the driver put there.
  c.body << "  (label " << lbl(irep.iseq.size()) << ")\n";
  c.line("(return)");
  // The dispatch after a protect call (emit_protect): a return left status 1 with ret written, which runs the ensure clause
  // (with retpend set) or returns; -1 goes to the region's end; each exit pc is taken from its status. A status that no exit
  // set falls to the region's end.
  // The dispatch of a base region (the ensure's, or a single rescue's): in the function's code, or in its host's function.
  std::set<const Region *> terminated;  // the parents whose body already ends (before their first nested dispatch)
  // a region's body must not fall through into a dispatch: its end is a fall-out (status -1, as finish_region's tail)
  auto terminate = [&](Region *par) {
    if (par == nullptr || !terminated.insert(par).second) return;
    Ctx &dc = *par->ctx;
    const std::string sp = dc.fresh();
    dc.line("(let " + sp + " (ptr unsigned_char) (offset " + kData + " 0))");
    dc.line("(store long " + sp + " (const long -1))");
    dc.line("(return)");
  };
  auto emit_dispatch_base = [&](Region *r) {
    Ctx &dc = r->parent != nullptr ? *r->parent->ctx : oc;
    terminate(r->parent);
    auto go = [&](std::size_t pc) { return host != nullptr ? host_go(pc) : lbl(pc); };
    dc.body << "  (label " << r->dispatch << ")\n";
    const std::string sp = dc.fresh(), st = dc.fresh(), back = dc.fresh(), fell = dc.fresh();
    dc.line("(let " + sp + " (ptr unsigned_char) (offset $\"rdata\" 0))");
    dc.line("(let " + st + " long (load long " + sp + "))");
    dc.line("(let " + back + " bool (eq long " + st + " (const long 1)))");
    {
      // A region leaves with status 2 (a return) or 3 (a break) when it held a pending exit (the region's epilogue, and
      // the value and home are in retval and rethome). Without an ensure clause the exit goes on at once; with one, it is
      // held (retpend 2 or 3) while the clause runs, and the clause's RAISEIF puts it back (emit_pending_exit).
      const std::string h2 = dc.fresh(), h3 = dc.fresh();
      dc.line("(let " + h2 + " bool (eq long " + st + " (const long 2)))");
      dc.line("(let " + h3 + " bool (eq long " + st + " (const long 3)))");
      if (ensure) {
        const std::string rp = dc.fresh();
        dc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
        dc.line("(if " + back + " (then (store long " + rp + " (const long 1)) (goto " + go(ens) + ")))");
        dc.line("(if " + h2 + " (then (store long " + rp + " (const long 2)) (goto " + go(ens) + ")))");
        dc.line("(if " + h3 + " (then (store long " + rp + " (const long 3)) (goto " + go(ens) + ")))");
      } else {
        dc.line("(if " + back + " (then (return)))");
        dc.line("(if " + h2 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 2) $\"retval\" $\"rethome\"))");
        dc.line("  (return)))");
        dc.line("(if " + h3 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 3) $\"retval\" $\"rethome\"))");
        dc.line("  (return)))");
      }
    }
    dc.line("(let " + fell + " bool (eq long " + st + " (const long -1)))");
    dc.line("(if " + fell + " (then (goto " + go(r->end) + ")))");
    for (std::size_t k : r->exits) {
      if (k == r->end) continue;
      const std::string hit = dc.fresh();
      dc.line("(let " + hit + " bool (eq long " + st + " (const long " + std::to_string(k + 2) + ")))");
      if (pend_targets.count(k) != 0) {
        const std::string rp = dc.fresh();
        dc.line("(let " + rp + " (ptr unsigned_char) (offset $\"retpend\" 0))");
        dc.line("(if " + hit + " (then (store long " + rp + " (const long " + std::to_string(k + 2) + ")) (goto " + go(ens) + ")))");
        continue;
      }
      dc.line("(if " + hit + " (then (goto " + go(k) + ")))");
    }
    dc.line("(goto " + go(r->end) + ")");
  };
  if (nest || mixed) {
    // nested mode: a region's dispatch is in its parent's function. The deepest regions go first: a dispatch can add an exit
    // to its parent, whose trampolines are written last.
    auto emit_dispatch_nested = [&](Region &r) {
      Region *par = r.parent;
      Ctx &dc = par != nullptr ? *par->ctx : oc;
      terminate(par);
      // the label of a target pc, valid in the parent's function: its own code, a nested region's entry, or an exit
      auto go = [&](std::size_t pc) -> std::string {
        Region *t = region_at(pc);
        if (t == par) return lbl(pc);
        if (t != nullptr && t->parent == par && pc == t->begin) return std::string("\"p") + std::to_string(pc) + "\"";
        if (par == nullptr) throw Refused("refused: a nested region's exit to pc " + std::to_string(pc) + " is not lowered yet");
        if (par->rec.empty() && !base_exit_ok(par, pc)) {
          throw Refused("refused: a jump out of an ensure-protected body (to pc " + std::to_string(pc) + ")");
        }
        par->exits.insert(pc);
        return std::string("\"x") + std::to_string(pc) + "\"";
      };
      dc.body << "  (label " << r.dispatch << ")\n";
      if (r.ens) {
        // several_ensures: every exit of the body runs the clause first, its status kept in the record (the fall-out, -1, and
        // an exit to the clause itself are none), and the clause's RAISEIF takes it here (emit_ensure_resume's labels)
        dc.line("(goto " + go(r.end) + ")");
        dc.body << "  (label \"eq" << r.tag << "\")\n";
      }
      const std::string sp = dc.fresh(), st = dc.fresh(), back = dc.fresh();
      dc.line("(let " + sp + " (ptr unsigned_char) (offset $\"" + r.rec + "\" 0))");
      dc.line("(let " + st + " long (load long " + sp + "))");
      dc.line("(let " + back + " bool (eq long " + st + " (const long 1)))");
      if (par == nullptr) {
        dc.line("(if " + back + " (then (return)))");
      } else {
        // a return out of the nested region is a return out of its parent: its status is 1 (the region's epilogue keeps it)
        const std::string pp = dc.fresh();
        dc.line("(let " + pp + " (ptr unsigned_char) (offset " + kData + " 0))");
        dc.line("(if " + back + " (then (store long " + pp + " (const long 1)) (return)))");
      }
      {
        // A pending return (2) or break (3) that the region held (its epilogue's mrbbc_unwind_hold, with the value and home in
        // the words 72 and 80 of its record) goes back into the global state, and this function leaves with it: the parent
        // holds it again in its own epilogue, and a block's function leaves with it for its caller (the single-region dispatch).
        const std::string h2 = dc.fresh(), h3 = dc.fresh();
        std::string val = "$\"retval\"", home = "$\"rethome\"";
        if (par != nullptr) {
          const std::string qv = dc.fresh(), qh = dc.fresh(), vv = dc.fresh(), hv = dc.fresh();
          dc.line("(let " + qv + " (ptr (ptr unsigned_char)) (offset " + kData + " 72))");
          dc.line("(let " + vv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qv + "))");
          dc.line("(let " + qh + " (ptr (ptr unsigned_char)) (offset " + kData + " 80))");
          dc.line("(let " + hv + " (ptr unsigned_char) (load (ptr unsigned_char) " + qh + "))");
          val = vv;
          home = hv;
        }
        dc.line("(let " + h2 + " bool (eq long " + st + " (const long 2)))");
        dc.line("(let " + h3 + " bool (eq long " + st + " (const long 3)))");
        dc.line("(if " + h2 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 2) " + val + " " + home + "))");
        dc.line("  (return)))");
        dc.line("(if " + h3 + " (then (eval (call void &\"mrbbc_unwind_release\" (const long 3) " + val + " " + home + "))");
        dc.line("  (return)))");
      }
      const std::string fell = dc.fresh();
      const std::string after = r.ens ? "\"ec" + r.tag + "\"" : go(r.end);
      dc.line("(let " + fell + " bool (eq long " + st + " (const long -1)))");
      dc.line("(if " + fell + " (then (goto " + after + ")))");
      for (std::size_t k : r.exits) {
        if (k == r.end) continue;
        const std::string hit = dc.fresh();
        dc.line("(let " + hit + " bool (eq long " + st + " (const long " + std::to_string(k + 2) + ")))");
        dc.line("(if " + hit + " (then (goto " + go(k) + ")))");
      }
      dc.line("(goto " + after + ")");
    };
    std::vector<Region *> order;
    for (Region *r : regions) {
      // nested mode's regions (in mixed mode, the extra ones), and with a host the base regions, its children
      if (!r->rec.empty() || host != nullptr) order.push_back(r);
    }
    std::stable_sort(order.begin(), order.end(), [](const Region *a, const Region *b) { return a->depth > b->depth; });
    for (Region *r : order) {
      if (r->rec.empty()) emit_dispatch_base(r);
      else emit_dispatch_nested(*r);
    }
    for (Region *r : regions) finish_region(*r);
  }
  if (host == nullptr) {
    for (Region *r : nest ? std::vector<Region *>() : base_regions) emit_dispatch_base(r);
  }

  const std::size_t frame_values = static_cast<std::size_t>(frame_regs) + slot_values(c);
  close_unwind_exit(c);
  const std::string body = expand_copies(c, root_frame(c, frame_regs, c.body.str(), "", rescue || nest, two ? "rsave" : mixed ? "nerr" : "rerr"));
  std::ostringstream fn;
  fn << "(function \"" << fname << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\")))";
  if (kind == Kind::Method) {
    fn << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\"))) (param %3 \"argc\" long)"
       << " (param %4 \"kw\" long)";
  } else if (kind == Kind::Class) {
    fn << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\")))";
  } else if (kind == Kind::Block) {
    fn << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"argc\" long) (param %3 \"frame\" (ptr (struct \"MV\")))"
       << " (param %4 \"home\" (ptr (struct \"MV\"))) (param %5 \"disp\" (ptr (struct \"MV\")))";
  }
  fn << ")\n";
  if (!c.heap) fn << "  (slot \"frame\" (struct \"MV\") " << kV() * frame_values << " " << kAlign() << ")\n";
  fn << "  (slot \"gcf\" (struct \"MV\") " << kGcFrameBytes << " 8)\n";
  for (const auto &s : c.raw_slots) fn << "  (slot \"" << s.first << "\" (struct \"MV\") " << s.second << " 8)\n";
  if (rescue) {
    // the record mrbbc_protect's region reads and writes (96 bytes: status, the frame, ret, argv, then the kind's words: blk,
    // argc, kw for a method; argc, frame, home, disp and the addresses of retval and rethome for a block) and the error
    // mrbbc_protect records (MrbbcCallError, 96 + 256 bytes and one value); rsave keeps the body's error while the rescue clause runs
    fn << "  (slot \"rdata\" (struct \"MV\") 96 8)\n";
    fn << "  (slot \"rerr\" (struct \"MV\") " << 352 + kV() << " 8)\n";
    if (ensure) fn << "  (slot \"retpend\" (struct \"MV\") 8 8)\n";
    if (two) fn << "  (slot \"rsave\" (struct \"MV\") " << 352 + kV() << " 8)\n";
    fn << "  (slot \"rethome\" (struct \"MV\") 8 8)\n";
  }
  if (nest) {
    fn << "  (slot \"rerr\" (struct \"MV\") " << 352 + kV() << " 8)\n";
    fn << "  (slot \"rethome\" (struct \"MV\") 8 8)\n";
  }
  if (mixed && !two) fn << "  (slot \"nerr\" (struct \"MV\") " << 352 + kV() << " 8)\n";
  if (nest || mixed) {
    for (const Region *ch : regions) {
      if (ch->parent == nullptr && !ch->rec.empty()) fn << "  (slot \"" << ch->rec << "\" (struct \"MV\") " << (carriers.count(ch) != 0 ? 120 : 96) << " 8)\n";
      if (ch->parent == nullptr && ch->ens) fn << "  (slot \"esave_" << ch->tag << "\" (struct \"MV\") " << 352 + kV() << " 8)\n";
    }
  }
  fn << body << ")\n";
  sh.functions += fn.str();

  for (Region *r : regions) {
    // The region's function: the record's words (the frame pointer at 16, ret at 24, argv at 32, blk at 40, argc at 48,
    // kw at 56) become %0..%4 and the frame's registers, then the region's code runs with its own GC record and slots.
    Ctx &rc = *r->ctx;
    std::ostringstream pre;
    const std::string fpv = rc.fresh();  // this region function's register frame, named in its own context
    const std::string fpp = rc.fresh();
    pre << "  (let " << fpp << " (ptr (ptr unsigned_char)) (offset " << kData << " 16))\n";
    pre << "  (let " << fpv << " (ptr unsigned_char) (load (ptr unsigned_char) " << fpp << "))\n";
    auto word = [&](std::size_t off, const std::string &name, const std::string &ty) {
      const std::string q = rc.fresh();
      pre << "  (let " << q << " (ptr " << ty << ") (offset " << kData << " " << off << "))\n";
      pre << "  (let " << name << " " << ty << " (load " << ty << " " << q << "))\n";
    };
    word(24, "%0", "(ptr (struct \"MV\"))");
    word(32, "%1", "(ptr (struct \"MV\"))");
    if (kind == Kind::Block) {
      // a block: argc, the creator's frame, the home and the disp (emit_protect)
      word(40, "%2", "long");
      word(48, "%3", "(ptr (struct \"MV\"))");
      word(56, "%4", "(ptr (struct \"MV\"))");
      word(64, "%5", "(ptr (struct \"MV\"))");
    } else if (kind == Kind::Class || kind == Kind::Main) {
      // a class body: blk, and the address of the body's visibility slot; the main program: ret, and the same address
      word(40, "%2", "(ptr (struct \"MV\"))");
      word(48, "%3", "(ptr unsigned_char)");
    } else {
      word(40, "%2", "(ptr (struct \"MV\"))");
      word(48, "%3", "long");
      word(56, "%4", "long");
    }
    if (nest || mixed) {
      pre << "  (let " << r->errp << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " " << errw << ")))\n";
    }
    for (unsigned i = 0; i < frame_regs; ++i) {
      pre << "  (let %" << (kFirstReg + static_cast<int>(i)) << " (ptr unsigned_char) (offset " << fpv << " " << kV() * i
          << "))\n";
    }
    const std::size_t region_values = slot_values(rc);
    std::ostringstream rfn;
    rfn << "(function \"" << r->fn << "\" (ret void) (params (param " << kData << " \"data\" (ptr unsigned_char)))\n";
    rfn << "  (slot \"frame\" (struct \"MV\") " << kV() * std::max<std::size_t>(region_values, 1) << " " << kAlign() << ")\n";
    rfn << "  (slot \"gcf\" (struct \"MV\") " << kGcFrameBytes << " 8)\n";
    if (nest || mixed) {
      for (const Region *ch : regions) {
        if (ch->parent == r && !ch->rec.empty()) rfn << "  (slot \"" << ch->rec << "\" (struct \"MV\") " << (carriers.count(ch) != 0 ? 120 : 96) << " 8)\n";
        if (ch->parent == r && ch->ens) rfn << "  (slot \"esave_" << ch->tag << "\" (struct \"MV\") " << 352 + kV() << " 8)\n";
      }
    }
    rfn << pre.str();
    // the body's `$"frame"` is the function's register frame (fpv, see above); the region's own slot named frame is its roots
    close_unwind_exit(rc);
    std::string rbody = rc.body.str();
    const std::string frame_tok = "$\"frame\"";
    for (std::size_t at = rbody.find(frame_tok); at != std::string::npos; at = rbody.find(frame_tok, at + fpv.size())) {
      rbody.replace(at, frame_tok.size(), fpv);
    }
    if (two && r == &reg2) {
      // the rescue clause's region: rsave is the outer function's (word errw of the record, emit_protect)
      const std::string sv = rc.fresh(), rsave_tok = "$\"rsave\"";
      rfn << "  (let " << sv << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " 8)))\n";
      for (std::size_t at = rbody.find(rsave_tok); at != std::string::npos; at = rbody.find(rsave_tok, at + 1)) {
        rbody.replace(at, rsave_tok.size(), sv);
      }
    }
    if (kind == Kind::Class || kind == Kind::Main) {
      // a class body's (or the main program's) visibility slot is the outer function's (word 48 of the record, %3)
      const std::string vis_tok = "$\"visibility\"";
      for (std::size_t at = rbody.find(vis_tok); at != std::string::npos; at = rbody.find(vis_tok, at + 2)) {
        rbody.replace(at, vis_tok.size(), "%3");
      }
    }
    if (nest || mixed) {
      // the error record of nested mode's regions (ntok: rerr, or mixed mode's nerr or rsave) is the record's errp
      for (std::size_t at = rbody.find(ntok); at != std::string::npos; at = rbody.find(ntok, at + r->errp.size())) {
        rbody.replace(at, ntok.size(), r->errp);
      }
    }
    if (carriers.count(r) != 0) {
      // the ensure's host and the regions around it: the function's records are words of the record (emit_protect_nested)
      for (const auto &[tok, off] : std::vector<std::pair<std::string, int>>{
               {"$\"retval\"", 72}, {"$\"rethome\"", 80}, {"$\"retpend\"", 96}, {"$\"rdata\"", 104}, {"$\"rerr\"", 112}}) {
        const std::string v = rc.fresh();
        rfn << "  (let " << v << " (ptr unsigned_char) (load (ptr unsigned_char) (offset " << kData << " " << off << ")))\n";
        for (std::size_t at = rbody.find(tok); at != std::string::npos; at = rbody.find(tok, at + v.size())) {
          rbody.replace(at, tok.size(), v);
        }
      }
    }
    rfn << expand_copies(rc, root_frame(rc, 0, rbody, kData)) << ")\n";
    sh.functions += rfn.str();
  }
}

// The function of an accessor (Shared::accessors), with a method's parameters: the reader gives self's instance variable
// (nil when it is not set) and the writer sets it to its argument and gives that. The call's count was checked by the
// lookup (mrbbc_def_in's 0 or 1), and the values are in the caller's frame, so the accessor needs no frame of its own.
void lower_accessor(Shared &sh, int id) {
  const auto &acc = sh.accessors.at(id);
  const std::string ivar = sym_arg(sh, acc.first);
  std::ostringstream fn;
  fn << "(function \"mrb_m" << id << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\"))) (param %3 \"argc\" long)"
     << " (param %4 \"kw\" long))\n";
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  if (acc.second) {
    fn << "  (let %5 (ptr unsigned_char) (offset %1 " << kV() << "))\n"
       << "  (eval (call void &\"" << sym_fn("mrbbc_setiv") << "\" %1 " << ivar << " %5))\n";
  }
  fn << "  (eval (call void &\"" << sym_fn("mrbbc_getiv") << "\" %0 %1 " << ivar << "))\n  (return))\n";
  sh.functions += fn.str();
}

// The function of the run-time reader or writer (Shared::dyn_reader, dyn_writer), with a method's parameters: the lookup that
// chose it gave the runtime the accessor's instance variable, which mrbbc_dyn_attr_call reads or sets (see lower_accessor).
void lower_dyn_accessor(Shared &sh, int id, bool writer) {
  std::ostringstream fn;
  fn << "(function \"mrb_m" << id << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\"))) (param %3 \"argc\" long)"
     << " (param %4 \"kw\" long))\n";
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  fn << "  (eval (call void &\"mrbbc_dyn_attr_call\" %0 %1 (const int " << (writer ? 1 : 0) << ")))\n  (return))\n";
  sh.functions += fn.str();
}

// The function of the define_method body (Shared::dm_id), with a method's parameters: the lookup that chose it gave the runtime
// the block of the method, which mrbbc_dm_call runs with the receiver as self (see mrbbc_define_method).
void lower_dm_body(Shared &sh, int id) {
  std::ostringstream fn;
  fn << "(function \"mrb_m" << id << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
     << " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\"))) (param %3 \"argc\" long)"
     << " (param %4 \"kw\" long))\n";
  fn << "  (eval (call void &\"mrbbc_method_frame\" (const long 0)))\n";
  fn << "  (eval (call void &\"mrbbc_dm_call\" %0 %1 %2 %3 %4))\n  (return))\n";
  sh.functions += fn.str();
}

// An explicit native i64 boundary, plus the vector thunk consumed by the shared boxed-call adapter.
// The Ruby body retains its existing MV ABI and dynamic definition lookup; no speculative type inference is implied.
void emit_i64_exports(Shared &sh, const LowerOptions &options) {
  std::set<std::string> seen;
  for (const std::string &name : options.i64_exports) {
    const auto letter = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; };
    bool valid = !name.empty() && letter(name[0]);
    for (char ch : name) valid = valid && (letter(ch) || (ch >= '0' && ch <= '9'));
    if (!valid || !seen.insert(name).second) throw Refused("refused: invalid or duplicate i64 export '" + name + "'");
    auto found = sh.top_methods.find(name);
    if (found == sh.top_methods.end()) throw Refused("refused: i64 export '" + name + "' is not a top-level method");
    const long arity = params_of(*found->second.front()).req;
    for (const mrb::Irep *body : found->second) {
      const Params p = params_of(*body);
      if (!fast_params(p) || p.req != arity)
        throw Refused("refused: i64 export '" + name + "' needs a fixed required-argument signature");
    }
    std::ostringstream out;
    out << "(function \"mrbbc_i64_" << name << "\" (ret long_long) (params";
    for (long i = 0; i < arity; i++) out << " (param %" << i << " \"a" << i << "\" long_long)";
    out << ")\n  (slot \"boxed\" (struct \"MV\") " << (arity + 3) * kV() << " " << kAlign() << ")\n"
        << "  (slot \"gcf\" (struct \"MV\") " << kGcFrameBytes << " 8)\n";
    long next = arity;
    auto fresh = [&]() { return "%" + std::to_string(next++); };
    const std::string blk = fresh(), ret = fresh();
    out << "  (let " << blk << " (ptr unsigned_char) (offset $\"boxed\" " << (arity + 1) * kV() << "))\n"
        << "  (let " << ret << " (ptr unsigned_char) (offset $\"boxed\" " << (arity + 2) * kV() << "))\n"
        << "  (eval (call void &\"mrbbc_gc_enter\" $\"gcf\" $\"boxed\" (const long " << arity + 3 << ")))\n";
    for (long i = 0; i < arity; i++) {
      const std::string arg = fresh();
      out << "  (let " << arg << " (ptr unsigned_char) (offset $\"boxed\" " << (i + 1) * kV() << "))\n"
          << "  (eval (call void &\"mrbbc_int_new\" " << arg << " %" << i << "))\n";
    }
    const std::string id = fresh(), result = fresh();
    out << "  (let " << id << " int (call int &\"mrbbc_find\" $\"boxed\" @\"" << symbol_data(sh, name)
        << "\" (const long " << arity << ") (const long 0)))\n"
        << "  (eval (call void &\"mrbbc_user_call\" " << id << " " << ret << " $\"boxed\" " << blk
        << " (const long " << arity << ")))\n"
        << "  (let " << result << " long_long (call long_long &\"mrbbc_int_require\" " << ret << "))\n"
        << "  (eval (call void &\"mrbbc_gc_leave\" $\"gcf\"))\n  (return " << result << "))\n";
    out << "(function \"mrbbc_i64v_" << name << "\" (ret long_long)"
        << " (params (param %0 \"closure\" (ptr void)) (param %1 \"args\" (ptr long_long)))\n";
    std::vector<std::string> args;
    next = 2;
    for (long i = 0; i < arity; i++) {
      const std::string ptr = fresh(), arg = fresh();
      out << "  (let " << ptr << " (ptr long_long) (offset %1 " << i * 8 << "))\n"
          << "  (let " << arg << " long_long (load long_long " << ptr << "))\n";
      args.push_back(arg);
    }
    const std::string value = fresh();
    out << "  (let " << value << " long_long (call long_long &\"mrbbc_i64_" << name << "\"";
    for (const std::string &arg : args) out << " " << arg;
    out << "))\n  (return " << value << "))\n";
    sh.functions += out.str();
  }
}

// The parameter list of a block or a method body, for Proc#arity, parameters and lambda? and Method#arity and parameters
// (mrbbc_proc_query): "L" (a lambda's or a method's), "P" (a proc's) or "U" (a form it does not describe: `&nil`, `**nil`), then
// " kind" or " kind:name" per parameter in order, the kinds and names of CRuby's Method#parameters (req, opt, rest, keyreq,
// key, keyrest, block; a destructured parameter has no name). The keywords are the body's KARGs in order, a keyword
// without a KEY_P test of its name being required.
std::string param_shape(const mrb::Irep *body, bool lambda) {
  if (body == nullptr) return "U";
  std::string out = lambda ? "L" : "P";
  Params p;
  if (!body_params(*body, p)) {
    // no ENTER: a block with no parameters (one with any has an ENTER first)
    for (const mrb::Insn &in : mrb::decode_iseq(*body)) {
      if (in.op == mrb::OP_ENTER) return "U";
    }
    return out;
  }
  if (p.noblock) return "U";
  auto name_of = [&](long reg) -> std::string {
    const std::size_t i = static_cast<std::size_t>(reg - 1);
    if (i >= body->lv.size() || body->lv[i].empty()) return "";
    const std::string &s = body->lv[i];
    for (char ch : s) {
      if (ch == ' ' || ch == '\n' || ch == ':') return "";
    }
    return ":" + s;
  };
  long reg = 1;
  for (long i = 0; i < p.req; ++i) out += " req" + name_of(reg++);
  for (long i = 0; i < p.opt; ++i) out += " opt" + name_of(reg++);
  if (p.rest != 0) out += " rest" + name_of(reg++);
  for (long i = 0; i < p.post; ++i) out += " req" + name_of(reg++);
  if (p.kd != 0) {
    std::set<std::string> optional;
    std::vector<std::pair<std::uint32_t, std::string>> kargs;
    for (const mrb::Insn &in : mrb::decode_iseq(*body)) {
      if (in.op == mrb::OP_KEY_P) optional.insert(sym_at(*body, in.args[1], in.pc));
      if (in.op == mrb::OP_KARG) kargs.emplace_back(in.args[0], sym_at(*body, in.args[1], in.pc));
    }
    // the required keywords first, then the optional ones (CRuby's order)
    for (const auto &ka : kargs) {
      if (optional.count(ka.second) == 0) out += " keyreq:" + ka.second;
    }
    for (const auto &ka : kargs) {
      if (optional.count(ka.second) != 0) out += " key:" + ka.second;
    }
    if (p.kdict) {
      const std::string nm = name_of(reg);
      out += " keyrest" + (nm.empty() ? std::string(":**") : nm);
    }
  }
  if (p.blk) {
    // the block's register, or the local a MOVE copies it to (where keyword parameters come between)
    std::string nm = name_of(p.block_slot());
    for (const mrb::Insn &in : mrb::decode_iseq(*body)) {
      if (!nm.empty()) break;
      if (in.op == mrb::OP_MOVE && in.args[1] == static_cast<std::uint32_t>(p.block_slot())) nm = name_of(in.args[0]);
    }
    out += " block" + (nm.empty() ? std::string(":&") : nm);
  }
  return out;
}

// A parameter-list data item (shape_line in mrbrt.c): the count of numbers and the index of each number's line among the
// distinct lines, as little-endian 16-bit words, then the distinct lines, each ended by a newline.
std::string shape_table(const std::vector<std::string> &lines) {
  std::map<std::string, unsigned> index;
  std::string head, text;
  auto u16 = [&](std::size_t v) {
    if (v > 0xffff) throw std::runtime_error("malformed: more than 65535 parameter lists");
    head += static_cast<char>(v & 0xff);
    head += static_cast<char>(v >> 8);
  };
  u16(lines.size());
  for (const std::string &l : lines) {
    auto it = index.find(l);
    if (it == index.end()) {
      it = index.emplace(l, static_cast<unsigned>(index.size())).first;
      text += l + "\n";
    }
    u16(it->second);
  }
  return head + text;
}

// The data items of the parameter lists (param_shape, shape_table): mrbbc_blk_shapes, a line per block by its number, and
// mrbbc_meth_shapes, a line per method by its number (U for an accessor or a body the lowering makes itself).
void param_shapes_data(Shared &sh) {
  // a module's numbers start at its bases: the lines of the numbers below are another module's, unknown here (U)
  std::vector<std::string> blocks(static_cast<std::size_t>(g_block_base), "U"), methods(static_cast<std::size_t>(g_method_base), "U");
  for (const mrb::Irep *b : sh.blocks) {
    const auto lit = sh.literal_block_of.find(b);
    const bool lambda = (sh.lambda_bodies.count(b) != 0) ||
                        (lit != sh.literal_block_of.end() && lit->second == "lambda" && sh.defined.count("lambda") == 0);
    blocks.push_back(param_shape(b, lambda));
  }
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    const bool special = id == sh.dm_id || id == sh.dyn_reader || id == sh.dyn_writer;
    methods.push_back(special ? std::string("U") : param_shape(sh.methods[m], true));
  }
  add_data(sh, "mrbbc_blk_shapes", shape_table(blocks));
  add_data(sh, "mrbbc_meth_shapes", shape_table(methods));
}

void collect_define_methods(Shared &sh) {
  // define_method and define_singleton_method of a program that defines no method of that name (Shared::dm_id): their literal
  // blocks are method bodies (a return leaves the block, as a lambda's does), and their literal names are names the program
  // defines (a self call or a receiver's call of one dispatches to the define_method body)
  std::set<std::string> names;
  for (const auto &cand : sh.dm_candidates) {
    const mrb::Irep *body = std::get<2>(cand);
    if (sh.defined.count(std::get<3>(cand)) != 0 || body == nullptr) continue;
    sh.dm_bodies.insert(body);
    sh.lambda_bodies.insert(body);
    sh.dm_sites[{std::get<0>(cand), std::get<1>(cand)}] = body;
  }
  for (const auto &nc : sh.dm_name_candidates) {
    if (sh.defined.count(nc.second) == 0) names.insert(nc.first);
  }
  for (const std::string &name : names) {
    sh.defined.insert(name);
    sh.in_class.insert(name);
  }
  // class_eval and the others (eval_block_site) of a program that defines no method of the name, on self or a program type
  for (const auto &cand : sh.eval_candidates) {
    const mrb::Irep *irep = std::get<0>(cand), *blk = std::get<2>(cand);
    const int kind = std::get<3>(cand);
    const std::string &recv = std::get<4>(cand);
    if (sh.defined.count(std::get<5>(cand)) != 0) continue;
    if (!recv.empty() && sh.type_names.count(recv.substr(2)) == 0) continue;
    if (sh.class_blocks.count(blk) != 0 || sh.dm_bodies.count(blk) != 0) continue;
    sh.eval_sites[{irep, std::get<1>(cand)}] = kind;
    sh.class_blocks.insert(blk);
  }
}

// --prune-uncalled (LowerOptions::prune_uncalled): the method bodies whose name nothing can call. A pruned def still
// defines its method (respond_to?, method_defined? and the visibility calls see it), but its body is a NoMethodError
// (mrbbc_user_call) and its blocks are not lowered.
//
// PRUNE_UNCALLED soundness: a method runs only through a name, and a name is a literal of the program (a send, super's
// enclosing def, a symbol or string literal of an irep that runs), a name from outside (the natives, keep_names, the
// runtime's implicit calls in implicit_call_names), or a Symbol made at run time. So a name none of those gives is
// never called, provided the program makes no Symbol at run time (no INTERN, to_sym, intern or reflection listing names:
// else nothing is pruned) and calls no method by a computed String (send("x#{n}") of a pruned name raises NoMethodError
// instead of running it; prune_strict refuses to prune when a send-like call's name is not a literal). Liveness is a
// fixpoint: the literals of a pruned body do not count, nor a def's own name unless its value (R[a] = the name) is read.
namespace prune {

// the names the VM or the runtime calls without a send of the name in the bytecode (conversions, hooks, operators the
// builtins call back); an embedding whose natives call more by name passes them in keep_names
const std::set<std::string> &implicit_call_names() {
  static const std::set<std::string> names = {
      "initialize", "initialize_copy", "initialize_clone", "initialize_dup", "to_s", "inspect", "==", "!=", "!", "equal?",
      "hash", "eql?", "<=>", "===", "=~", "each", "each_pair", "call", "coerce", "method_missing", "respond_to_missing?",
      "respond_to?", "inherited", "included", "extended", "prepended", "method_added", "singleton_method_added",
      "const_missing", "to_str", "to_ary", "to_a", "to_proc", "to_hash", "to_h", "to_int", "to_i", "to_f", "to_r", "to_c",
      "to_sym", "succ", "size", "length", "begin", "end", "first", "last", "exclude_end?", "exception", "message",
      "backtrace", "full_message", "detailed_message", "cause", "new", "allocate", "dup", "clone", "freeze", "frozen?",
      "class", "nil?", "[]", "[]=", "+", "-", "*", "/", "%", "**", "-@", "+@", "~", "<<", ">>", "&", "|", "^", "<", ">",
      "<=", ">=", "!~", "next", "rewind", "peek", "deconstruct", "deconstruct_keys", "marshal_dump", "marshal_load",
      "_dump", "_load", "__svalue", "keys", "values", "key?", "fetch", "join", "name", "to_enum", "enum_for",
      // a redirected $stdout or $stderr (warn, puts, print, p)
      "puts", "print", "write", "printf", "putc", "flush", "sync", "sync=", "fileno", "tty?", "isatty"};
  return names;
}

// the calls that make a Symbol of a name the program may not spell (PRUNE_UNCALLED)
bool makes_symbols(const std::string &call) {
  static const std::set<std::string> names = {
      "to_sym", "intern", "methods", "public_methods", "private_methods", "protected_methods", "singleton_methods",
      "instance_methods", "public_instance_methods", "private_instance_methods", "protected_instance_methods",
      "local_variables", "all_symbols", "constants"};
  return names.count(call) != 0;
}

// the calls that run or copy a method by a name operand (their first argument)
bool calls_by_name(const std::string &call) {
  static const std::set<std::string> names = {"send", "__send__", "public_send", "method", "public_method", "singleton_method",
                                              "instance_method", "public_instance_method", "alias_method"};
  return names.count(call) != 0;
}

bool is_send(int op) {
  return op == mrb::OP_SEND || op == mrb::OP_SEND0 || op == mrb::OP_SENDB || op == mrb::OP_SSEND || op == mrb::OP_SSEND0 ||
         op == mrb::OP_SSENDB;
}

// Whether insns[k] sets R[a] without reading it (the value R[a] had is dead there).
bool kills(const std::vector<mrb::Insn> &insns, std::size_t k, std::uint32_t a) {
  if (k < insns.size() && ext_prefix(insns[k])) ++k;
  if (k >= insns.size() || insns[k].args.empty() || insns[k].args[0] != a) return false;
  const mrb::Insn &in = insns[k];
  switch (in.op) {
    case mrb::OP_MOVE: return in.args[1] != a;
    case mrb::OP_LOADL: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0:
    case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5:
    case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADSYM:
    case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE: case mrb::OP_GETGV:
    case mrb::OP_GETSV: case mrb::OP_GETIV: case mrb::OP_GETCV: case mrb::OP_GETCONST: case mrb::OP_GETUPVAR:
    case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_SYMBOL: case mrb::OP_LAMBDA: case mrb::OP_BLOCK:
    case mrb::OP_METHOD: case mrb::OP_TCLASS: case mrb::OP_OCLASS: case mrb::OP_TDEF: case mrb::OP_SSEND:
    case mrb::OP_SSEND0: case mrb::OP_SSENDB:
      return true;
    default:
      return false;
  }
}

struct Body {
  std::vector<std::string> refs;                                 // the names the irep's instructions and literals give
  std::vector<std::pair<std::string, const mrb::Irep *>> defs;   // its defs: (name, body)
  std::vector<const mrb::Irep *> others;                         // its other children (blocks, class bodies)
  bool makes_symbols = false;
  std::size_t dynamic_sends = 0;                                 // send-like calls of a name that is not a literal
  std::string where;                                             // the first of those, for the message
};

struct Scan {
  std::map<const mrb::Irep *, Body> bodies;
  // a class body -> its parent and the index of the EXEC that runs it (a RETURN of the body gives the EXEC's value)
  std::map<const mrb::Irep *, std::pair<const mrb::Irep *, std::size_t>> exec_of;
  const mrb::Irep *root = nullptr;

  // Whether the value R[a] holds after insns[k - 1] of irep is dead: the next instruction kills it, or returns it from the
  // main program or from a class body whose EXEC's value is dead.
  bool dead_after(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t k, std::uint32_t a, int depth = 0) {
    if (depth > 64) return false;
    if (kills(insns, k, a)) return true;
    if (k < insns.size() && ext_prefix(insns[k])) ++k;
    if (k >= insns.size()) return false;
    const mrb::Insn &in = insns[k];
    // an instruction that writes another register and reads none but its own (a run of defs) is passed over
    if (!in.args.empty() && in.args[0] != a && kills(insns, k, in.args[0]) && (in.op != mrb::OP_MOVE || in.args[1] != a) &&
        !is_send(in.op))
      return dead_after(irep, insns, k + 1, a, depth + 1);
    if (in.op == mrb::OP_SDEF && in.args[0] != a) return dead_after(irep, insns, k + 1, a, depth + 1);
    if (in.op == mrb::OP_STOP && &irep == root) return true;
    // `private def x`: the visibility call takes the def's name without calling it, and gives it back
    if (in.op == mrb::OP_SSEND && in.args.at(0) + 1 == a && (in.args.at(2) & 0xff) == 1) {
      static const std::set<std::string> visibility = {"private", "protected", "public", "module_function",
                                                       "private_class_method", "public_class_method"};
      if (visibility.count(sym_at(irep, in.args.at(1), in.pc)) == 0) return false;
      return dead_after(irep, insns, k + 1, in.args.at(0), depth + 1);
    }
    // a return of another register leaves the frame (R[a] holds a def's value, a temporary no block captures)
    if (in.op == mrb::OP_RETURN && in.args.at(0) != a) return true;
    if (in.op == mrb::OP_RETSELF || in.op == mrb::OP_RETNIL || in.op == mrb::OP_RETTRUE || in.op == mrb::OP_RETFALSE) return true;
    if (in.op != mrb::OP_RETURN) return false;
    if (&irep == root) return true;
    const auto up = exec_of.find(&irep);
    if (up == exec_of.end()) return false;
    const mrb::Irep &parent = *up->second.first;
    const std::vector<mrb::Insn> pins = mrb::decode_iseq(parent);
    const std::size_t e = up->second.second;
    return dead_after(parent, pins, e + 1, pins[e].args.at(0), depth + 1);
  }

  void walk(const mrb::Irep &irep) {
    for (const mrb::Irep &child : irep.reps) walk(child);
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
    for (std::size_t i = 0; i < insns.size(); ++i)
      if (insns[i].op == mrb::OP_EXEC) exec_of[&child_at(irep, insns[i].args.at(1), insns[i].pc)] = {&irep, i};
  }

  void scan(const mrb::Irep &irep) {
    Body &b = bodies[&irep];
    const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
    std::vector<bool> def_child(irep.reps.size(), false);
    std::vector<bool> sym_used(irep.syms.size(), false);
    auto ref_sym = [&](std::uint32_t s, std::size_t pc) {
      b.refs.push_back(sym_at(irep, s, pc));
      if (s < sym_used.size()) sym_used[s] = true;
    };
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (ext_prefix(in)) continue;
      switch (in.op) {
        case mrb::OP_LOADSYM: case mrb::OP_GETGV: case mrb::OP_SETGV: case mrb::OP_GETSV: case mrb::OP_SETSV:
        case mrb::OP_GETIV: case mrb::OP_SETIV: case mrb::OP_GETCV: case mrb::OP_SETCV: case mrb::OP_GETCONST:
        case mrb::OP_SETCONST: case mrb::OP_GETMCNST: case mrb::OP_SETMCNST: case mrb::OP_KEY_P: case mrb::OP_KARG:
        case mrb::OP_CLASS: case mrb::OP_MODULE:
          ref_sym(in.args.at(1), in.pc);
          // Marshal.load and JSON's symbolize_names make Symbols of the data's names
          if ((in.op == mrb::OP_GETCONST && sym_at(irep, in.args[1], in.pc) == "Marshal") ||
              (in.op == mrb::OP_LOADSYM && sym_at(irep, in.args[1], in.pc) == "symbolize_names"))
            b.makes_symbols = true;
          break;
        case mrb::OP_ALIAS:
          ref_sym(in.args.at(0), in.pc);
          ref_sym(in.args.at(1), in.pc);
          break;
        case mrb::OP_UNDEF:
          ref_sym(in.args.at(0), in.pc);
          break;
        case mrb::OP_INTERN:
          b.makes_symbols = true;
          break;
        case mrb::OP_TDEF: case mrb::OP_SDEF: case mrb::OP_DEF: {
          std::uint32_t child = 0;
          bool ok = in.op != mrb::OP_DEF;
          if (ok) {
            child = in.args.at(2);
          } else {
            const std::size_t m = before(insns, i);
            if (m < insns.size() && wide_def(insns, m) == &in) {
              child = insns[m].args.at(1);
              ok = true;
            }
          }
          if (!ok) {  // not a def the lowering takes: the name counts, and the METHOD's child stays a live child
            ref_sym(in.args.at(1), in.pc);
            break;
          }
          b.defs.emplace_back(sym_at(irep, in.args.at(1), in.pc), &child_at(irep, child, in.pc));
          if (child < def_child.size()) def_child[child] = true;
          if (!dead_after(irep, insns, i + 1, in.args.at(0))) ref_sym(in.args.at(1), in.pc);
          else if (in.args.at(1) < sym_used.size()) sym_used[in.args.at(1)] = true;
          break;
        }
        default:
          if (is_send(in.op)) {
            ref_sym(in.args.at(1), in.pc);
            const std::string &call = sym_at(irep, in.args.at(1), in.pc);
            if (makes_symbols(call)) b.makes_symbols = true;
            const unsigned n = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : (in.args.at(2) & 0x0f);
            std::string lit;
            if (calls_by_name(call) && n != 0 && (n == 15 || !literal_name(irep, insns, i, in.args[0] + 1, lit) ||
                                        (call == "alias_method" && !literal_name(irep, insns, i, in.args[0] + 2, lit)))) {
              if (b.dynamic_sends++ == 0) b.where = call + " at pc " + std::to_string(in.pc);
            }
          }
          break;
      }
    }
    // a symbol no instruction above reads (an operand form the scan does not know) counts as a reference
    for (std::size_t s = 0; s < irep.syms.size(); ++s)
      if (!sym_used[s] && !(s < irep.sym_null.size() && irep.sym_null[s])) b.refs.push_back(irep.syms[s]);
    for (const mrb::Pool &k : irep.pool)
      if (k.kind == mrb::Pool::Kind::Str) b.refs.push_back(k.s);
    for (std::size_t c = 0; c < irep.reps.size(); ++c)
      if (!def_child[c]) b.others.push_back(&irep.reps[c]);
    for (const mrb::Irep &child : irep.reps) scan(child);
  }
};

}  // namespace prune

// The method bodies --prune-uncalled leaves out (PRUNE_UNCALLED), or none, with the reason on stderr, when that is unsound.
std::set<const mrb::Irep *> prune_uncalled_bodies(const mrb::Module &module, const LowerOptions &options) {
  prune::Scan scan;
  scan.root = &module.root;
  scan.walk(module.root);
  scan.scan(module.root);
  std::set<std::string> live(prune::implicit_call_names().begin(), prune::implicit_call_names().end());
  live.insert(options.native_methods.begin(), options.native_methods.end());
  live.insert(options.keep_names.begin(), options.keep_names.end());
  live.insert(options.i64_exports.begin(), options.i64_exports.end());
  std::set<const mrb::Irep *> reached;
  std::map<std::string, std::vector<const mrb::Irep *>> waiting;  // a name not live yet -> the bodies its defs give
  std::vector<const mrb::Irep *> work{&module.root};
  auto name_live = [&](const std::string &name) {
    if (!live.insert(name).second) return;
    const auto w = waiting.find(name);
    if (w == waiting.end()) return;
    for (const mrb::Irep *body : w->second) work.push_back(body);
    waiting.erase(w);
  };
  while (!work.empty()) {
    const mrb::Irep *irep = work.back();
    work.pop_back();
    if (!reached.insert(irep).second) continue;
    const prune::Body &b = scan.bodies.at(irep);
    for (const std::string &r : b.refs) name_live(r);
    for (const auto &d : b.defs) {
      if (live.count(d.first) != 0) work.push_back(d.second);
      else waiting[d.first].push_back(d.second);
    }
    for (const mrb::Irep *o : b.others) work.push_back(o);
  }
  std::size_t dynamic = 0;
  std::string where;
  for (const mrb::Irep *irep : reached) {
    const prune::Body &b = scan.bodies.at(irep);
    if (b.makes_symbols) {
      std::fprintf(stderr, "mrbbc_lower: --prune-uncalled prunes nothing: the program makes Symbols at run time\n");
      return {};
    }
    if (b.dynamic_sends != 0 && dynamic == 0) where = b.where;
    dynamic += b.dynamic_sends;
  }
  if (dynamic != 0 && options.prune_strict) {
    std::fprintf(stderr, "mrbbc_lower: --prune-uncalled=strict prunes nothing: %zu calls by a computed name (%s)\n", dynamic,
                 where.c_str());
    return {};
  }
  std::set<const mrb::Irep *> pruned;
  for (const auto &w : waiting)
    for (const mrb::Irep *body : w.second)
      if (reached.count(body) == 0) pruned.insert(body);
  std::fprintf(stderr, "mrbbc_lower: --prune-uncalled: %zu method bodies of %zu names left out; %zu calls by a computed name%s%s\n",
               pruned.size(), waiting.size(), dynamic, dynamic != 0 ? ", the first " : "", where.c_str());
  return pruned;
}

// The mrbgem layers of the options (mrb_gems.hpp), when a gem is out, and the module's symbols they check.
void setup_gems(Shared &sh, const mrb::Module &module, const LowerOptions &options) {
  if (!options.gems_set && options.without_gems.empty()) return;
  auto layers = std::make_unique<GemLayers>(options.gems, options.gems_set, options.without_gems);
  if (!layers->any_removed()) return;
  sh.gems = std::move(layers);
  std::function<void(const mrb::Irep &)> walk = [&](const mrb::Irep &irep) {
    sh.program_syms.insert(irep.syms.begin(), irep.syms.end());
    for (const auto &child : irep.reps) walk(child);
  };
  walk(module.root);
}

}  // namespace

// The gems the program can leave out (mrb_lower.hpp). A gem is used when a name the program can call is a method it
// provides on a builtin receiver (GemLayers::tokens, the test of a send site's guard), or one of its classes is a constant
// the program can name. The names are the module's symbols (which a literal and a dynamic send alike name: the gem tables
// of a dynamic send take the program's symbols too), the identifier-like strings of its pools (send("name")), and the
// operators of its operator instructions (ADD is a send of +, GETIDX of []: their names are no symbol of the irep).
// kRuntimeDispatchNames, which mrbrt.c calls by name itself (the conversions, hash and eql?, ===, to_proc, ...), count
// too, on a core receiver only: a class of the gem's own has no instance unless the program names the gem's class or
// method. A program that can make a Symbol at run time (an INTERN, to_sym, intern, Marshal) and call a method by one
// (kTracedReflection, const_get) may name any method: it uses every gem. Taking a gem out takes out the gems that depend
// on it (GemLayers), so the gems are tried one at a time against what is already out, and a gem stays when taking it
// out would hide a used name. An open-world module (--module) is one of several in one runtime, whose names it does
// not see: it keeps every gem.
std::vector<std::string> unused_gems(const mrb::Module &module, const LowerOptions &options, std::string *why) {
  static const char *const kRuntimeDispatchNames[] = {
      "to_s", "inspect", "to_str", "to_ary", "to_a", "to_hash", "to_proc", "to_i", "to_int", "to_f", "hash", "eql?", "==",
      "===", "=~", "!~", "<=>", "call", "each", "initialize", "initialize_copy", "coerce", "method_missing",
      "respond_to_missing?"};
  std::set<std::string> names;
  bool makes_symbols = false, reflects = false;
  auto identifier = [](const std::string &v) {
    if (v.empty() || v.size() > 64) return false;
    for (unsigned char ch : v)
      if (!(std::isalnum(ch) || ch == '_' || ch == '?' || ch == '!' || ch == '=')) return false;
    return true;
  };
  std::function<void(const mrb::Irep &)> walk = [&](const mrb::Irep &irep) {
    for (const std::string &sym : irep.syms) {
      names.insert(sym);
      if (sym == "to_sym" || sym == "intern" || sym == "Marshal") makes_symbols = true;
      if (kTracedReflection.count(sym) != 0 || sym == "const_get") reflects = true;
    }
    for (const mrb::Pool &p : irep.pool)
      if (p.kind == mrb::Pool::Kind::Str && identifier(p.s)) names.insert(p.s);
    for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
      switch (in.op) {
        case mrb::OP_INTERN: makes_symbols = true; break;
        case mrb::OP_ADD: case mrb::OP_ADDI: case mrb::OP_ADDILV: names.insert("+"); break;
        case mrb::OP_SUB: case mrb::OP_SUBI: case mrb::OP_SUBILV: names.insert("-"); break;
        case mrb::OP_MUL: names.insert("*"); break;
        case mrb::OP_DIV: names.insert("/"); break;
        case mrb::OP_EQ: names.insert("=="); break;
        case mrb::OP_LT: names.insert("<"); break;
        case mrb::OP_LE: names.insert("<="); break;
        case mrb::OP_GT: names.insert(">"); break;
        case mrb::OP_GE: names.insert(">="); break;
        case mrb::OP_GETIDX: names.insert("[]"); break;
        case mrb::OP_SETIDX: names.insert("[]="); break;
        default: break;
      }
    }
    for (const auto &child : irep.reps) walk(child);
  };
  walk(module.root);
  std::vector<std::string> out;
  if (options.module_mode) {
    if (why != nullptr) *why = "an open-world module (--module): the other modules may name any gem's methods";
    return out;
  }
  if (makes_symbols && reflects) {
    if (why != nullptr) *why = "the program makes Symbols at run time and calls methods by name: it may call any gem's";
    return out;
  }
  std::set<std::string> gem_classes;
  for (const gem_table::GemClass &c : gem_table::kGemClasses) gem_classes.insert(c.name);
  // a receiver of tokens that is a core class (a token is "C", or "C." for C's singleton methods)
  auto core_receiver = [&](const std::string &tokens) {
    std::istringstream in(tokens);
    std::string t;
    while (in >> t) {
      if (!t.empty() && t.back() == '.') t.pop_back();
      if (gem_classes.count(t) == 0) return true;
    }
    return false;
  };
  std::vector<std::string> without = options.without_gems;
  for (const std::string &g : GemLayers(options.gems, options.gems_set, options.without_gems).listing()) {
    if (g[0] == '-') continue;
    without.push_back(g);
    const GemLayers trial(options.gems, options.gems_set, without);
    bool used = false;
    for (const std::string &h : trial.hidden_classes()) used = used || names.count(h) != 0;
    for (auto it = names.begin(); !used && it != names.end(); ++it) used = !trial.tokens(*it).empty();
    for (const char *name : kRuntimeDispatchNames) used = used || core_receiver(trial.tokens(name));
    if (used) {
      without.pop_back();
    } else {
      out.push_back(g);
    }
  }
  return out;
}

std::vector<std::string> report_refusals(const mrb::Module &module, const LowerOptions &options, std::size_t *functions) {
  if (options.value_bytes != 16 && options.value_bytes != 8 && options.value_bytes != 4) {
    throw std::runtime_error("the value layout is 16, 8 or 4 bytes");
  }
  if (options.pointer_bytes != 8 && options.pointer_bytes != 4) throw std::runtime_error("the pointer size is 8 or 4 bytes");
  g_value_bytes = options.value_bytes;
  g_pointer_bytes = options.pointer_bytes;
  g_no_ic = options.no_ic;
  g_live_roots = options.live_roots;
  g_ver_loops = options.ver_loops;
  g_shared_dispatch = options.shared_dispatch;
  g_no_flt_inline = options.no_flt_inline;
  g_enter_inline = !options.no_enter_inline;
  g_send_ic_inline = !options.no_send_ic_inline;
  g_no_mul_inline = options.no_mul_inline;
  g_sym_ids = options.sym_ids;
  set_module_options(options);
  std::vector<std::string> out;
  struct Reset {
    ~Reset() { g_report = nullptr; }
  } reset;
  g_report = &out;
  Shared sh;
  sh.dbg_filenames = &module.dbg_filenames;
  sh.native_names.insert(options.native_methods.begin(), options.native_methods.end());
  if (g_module_mode) sh.native_names.insert("initialize");  // an earlier or later module's initialize is looked up too
  if (options.prune_uncalled) sh.pruned = prune_uncalled_bodies(module, options);
  setup_gems(sh, module, options);
  collect(sh, module.root, Kind::Main, true, true, nullptr);
  collect_define_methods(sh);
  // a body whose scan stops (a malformed operand past a refused instruction) is reported and the next body goes on
  auto scan = [&](const mrb::Irep &irep, const std::string &fname, Kind kind) {
    try {
      lower_irep(sh, irep, fname, kind);
    } catch (const std::runtime_error &e) {
      out.push_back(fname + ": stopped: " + e.what());
    }
  };
  scan(module.root, "mrb_irep_0", Kind::Main);
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    if (sh.methods[m] != nullptr && sh.pruned.count(sh.methods[m]) == 0)
      scan(*sh.methods[m], "mrb_m" + std::to_string(g_method_base + static_cast<int>(m)), Kind::Method);  // an accessor has no body
  }
  for (std::size_t k = 0; k < sh.classes.size(); ++k) scan(*sh.classes[k], "mrb_k" + std::to_string(k), Kind::Class);
  for (std::size_t b = 0; b < sh.blocks.size(); ++b) scan(*sh.blocks[b], "mrb_b" + std::to_string(g_block_base + static_cast<int>(b)), Kind::Block);
  if (functions != nullptr) *functions = 1 + sh.methods.size() + sh.classes.size() + sh.blocks.size();
  return out;
}

namespace {

// sym_arg's markers as indexes into mrbbc_symtab, the most used name first, the table itself, and the call that hands it to
// the runtime ahead of mrb_irep_0's code (every other function of the module runs after it).
void number_sym_ids(Shared &sh) {
  const std::size_t n = sh.sym_id_items.size();
  std::vector<std::size_t> uses(n, 0);
  std::string &text = sh.functions;
  for (std::size_t at = text.find('\001'); at != std::string::npos; at = text.find('\001', at + 1)) {
    const std::size_t end = text.find('\001', at + 1);
    ++uses.at(std::stoul(text.substr(at + 1, end - at - 1)));
    at = end;
  }
  std::vector<std::size_t> order(n);
  for (std::size_t i = 0; i < n; ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return uses[a] > uses[b]; });
  std::vector<std::size_t> index(n);
  for (std::size_t k = 0; k < n; ++k) index[order[k]] = k;
  std::string out;
  out.reserve(text.size());
  std::size_t from = 0;
  for (std::size_t at = text.find('\001'); at != std::string::npos; at = text.find('\001', from)) {
    const std::size_t end = text.find('\001', at + 1);
    out.append(text, from, at - from);
    out += std::to_string(index[std::stoul(text.substr(at + 1, end - at - 1))]);
    from = end + 1;
  }
  out.append(text, from, std::string::npos);
  const std::string head = "(function \"mrb_irep_0\" ";
  std::size_t body = out.find(head);
  if (body == std::string::npos) throw std::runtime_error("--sym-ids: the module has no mrb_irep_0");
  body = out.find('\n', body) + 1;
  while (out.compare(body, 8, "  (slot ") == 0) body = out.find('\n', body) + 1;
  out.insert(body, "  (eval (call void &\"mrbbc_symtab_init\" @\"mrbbc_symtab\"))\n");
  text = std::move(out);
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  sh.data << "(global \"mrbbc_symtab\" (const (array " << n << " (ptr char))) " << n * pb << " " << pb << " (static) (init";
  for (std::size_t k = 0; k < n; ++k) sh.data << " (addr " << k * pb << " (ptr char) @\"" << sh.sym_id_items[order[k]] << "\" 0)";
  sh.data << "))\n";
}

}  // namespace

// --world-enter: a call of mrbbc_world_enter_call with the body's number and its call (argv, blk, argc, kw) at the start of
// each method body mrb_mN (and its second entry mrb_mN_y, pblk_lower_entries), after its slots
// (docs/notes/mrbbc-world-image.md).
static std::string world_enter_hooks(const std::string &text) {
  static const std::string head = "(function \"mrb_m";
  std::string out;
  out.reserve(text.size() + text.size() / 16);
  std::size_t from = 0;
  for (std::size_t at = text.find(head); at != std::string::npos; at = text.find(head, from)) {
    std::size_t digits = at + head.size(), end = digits;
    while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end]))) ++end;
    std::size_t body = text.find('\n', at);
    const bool second = text.compare(end, 3, "_y\"") == 0;
    if (end == digits || end >= text.size() || (text[end] != '"' && !second) || body == std::string::npos ||
        text.find("(param %4 \"kw\" long)", at) > body) {
      out.append(text, from, at + head.size() - from);
      from = at + head.size();
      continue;
    }
    ++body;
    while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
    out.append(text, from, body - from);
    out += "  (eval (call void &\"mrbbc_world_enter_call\" (const int " + text.substr(digits, end - digits) +
           ") %1 %2 %3 %4))\n";
    from = body;
  }
  out.append(text, from, std::string::npos);
  return out;
}

// The instruction of body at pc.
mrb::Insn pblk_insn_at(const mrb::Irep &body, std::size_t pc) {
  for (const mrb::Insn &in : mrb::decode_iseq(body)) {
    if (in.pc == pc) return in;
  }
  throw std::runtime_error("malformed: no instruction at pc " + std::to_string(pc));
}

// The second entries (pblk_sites): each method that a site may call with its block's record, lowered again as mrb_m<n>_y,
// whose yields call the blocks of its sites (pblk_direct).
void pblk_lower_entries(Shared &sh) {
  for (const auto &e : sh.pb.blocks) {
    const mrb::Irep &body = *sh.methods[e.first];
    for (const auto &[pc, kind] : pblk_body(sh, body).fwds) {
      const mrb::Insn in = pblk_insn_at(body, pc);
      PblkSite s;
      s.fwd = true;
      s.call_pc = pc;
      s.kind = kind;
      s.recv = in.args[0];
      s.reg = block_reg(in.args[0], in.args[2] & 0x0f, in.args[2] >> 4);
      s.name = sym_at(body, in.args[1], pc);
      const auto named = sh.methods_named.find(s.name);
      if (named != sh.methods_named.end()) {
        for (int m : named->second) {
          if (m >= 0 && static_cast<std::size_t>(m) < sh.methods.size() && sh.methods[m] != nullptr && m != sh.dm_id &&
              m != sh.dyn_reader && m != sh.dyn_writer && pblk_body(sh, *sh.methods[m]).ok &&
              pblk_body(sh, *sh.methods[m]).fwds.empty())
            s.ids.insert(m);
        }
      }
      sh.pb.fwd_sites[&body][pc] = std::move(s);
    }
    sh.pb.entry = e.first;
    lower_irep(sh, *sh.methods[e.first], "mrb_m" + std::to_string(e.first) + "_y", Kind::Method);
  }
  sh.pb.entry = -1;
}

// The entries of methods specialized by argument types that call sites asked for (spec_call), each its body lowered again as
// mrb_m<n>_t<k> with its parameters' facts seeded (type_facts); an entry's own calls may ask for more.
void spec_lower_entries(Shared &sh) {
  for (std::size_t i = 0; i < sh.spec.pending.size(); ++i) {
    const auto [m, k] = sh.spec.pending[i];
    const std::vector<int> t = sh.spec.variants[m][static_cast<std::size_t>(k)];
    sh.spec.seed.clear();
    for (std::size_t j = 0; j < t.size(); ++j) {
      if (t[j] != kTyNone) sh.spec.seed[static_cast<std::uint32_t>(j + 1)] = t[j];
    }
    sh.spec.seed_irep = method_body(sh, m);
    lower_irep(sh, *method_body(sh, m), "mrb_m" + std::to_string(m) + "_t" + std::to_string(k), Kind::Method);
    sh.spec.seed_irep = nullptr;
  }
}

std::string lower_module(const mrb::Module &module, const std::string &source_name, const LowerOptions &options) {
  if (options.value_bytes != 16 && options.value_bytes != 8 && options.value_bytes != 4) {
    throw std::runtime_error("the value layout is 16, 8 or 4 bytes");
  }
  if (options.pointer_bytes != 8 && options.pointer_bytes != 4) throw std::runtime_error("the pointer size is 8 or 4 bytes");
  g_value_bytes = options.value_bytes;
  g_pointer_bytes = options.pointer_bytes;
  g_no_ic = options.no_ic;
  g_live_roots = options.live_roots;
  g_ver_loops = options.ver_loops;
  g_shared_dispatch = options.shared_dispatch;
  g_no_flt_inline = options.no_flt_inline;
  g_enter_inline = !options.no_enter_inline;
  g_send_ic_inline = !options.no_send_ic_inline;
  g_no_mul_inline = options.no_mul_inline;
  g_sym_ids = options.sym_ids;
  set_module_options(options);
  const mrb::Irep &root = module.root;
  Shared sh;
  sh.dbg_filenames = &module.dbg_filenames;
  sh.native_names.insert(options.native_methods.begin(), options.native_methods.end());
  if (g_module_mode) sh.native_names.insert("initialize");  // an earlier or later module's initialize is looked up too
  if (options.prune_uncalled) sh.pruned = prune_uncalled_bodies(module, options);
  setup_gems(sh, module, options);
  collect(sh, root, Kind::Main, true, true, nullptr);
  collect_define_methods(sh);
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    std::string name;
    if (id == sh.dm_id) {
      continue;  // the define_method body has no name of its own either (emit_method_branches adds it to every name)
    } else if (id == sh.dyn_reader || id == sh.dyn_writer) {
      continue;  // a run-time accessor has no name of its own (emit_method_branches adds it to the names it may take)
    } else if (sh.methods[m] != nullptr) {
      name = sh.method_names.at(sh.methods[m]);
    } else {  // an accessor: its instance variable without the @ (a Data member's plain name), and = for the writer
      const auto &acc = sh.accessors.at(id);
      name = (acc.first[0] == '@' ? acc.first.substr(1) : acc.first) + (acc.second ? "=" : "");
    }
    sh.methods_named[name].push_back(id);
  }
  // Alias chains may precede their source in the scan (in another class or a later reopening). Compute every possible
  // body to dispatch, while the runtime copies only the definition visible when ALIAS actually executes.
  bool changed;
  do {
    changed = false;
    for (const auto &alias : sh.aliases) {
      const auto source = sh.methods_named[alias.second];
      auto &dest = sh.methods_named[alias.first];
      for (int id : source) {
        if (std::find(dest.begin(), dest.end(), id) == dest.end()) { dest.push_back(id); changed = true; }
      }
    }
  } while (changed);
  if (options.trace_reflection) trace_reflection_sites(sh);
  esc_prepare(sh);
  stk_prepare(sh, root);
  pblk_prepare(sh, root);
  lower_irep(sh, root, "mrb_irep_0", Kind::Main);
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    const int id = g_method_base + static_cast<int>(m);
    if (id == sh.dm_id) {
      lower_dm_body(sh, id);
    } else if (id == sh.dyn_reader || id == sh.dyn_writer) {
      lower_dyn_accessor(sh, id, id == sh.dyn_writer);
    } else if (sh.methods[m] == nullptr) {
      lower_accessor(sh, id);
    } else if (sh.pruned.count(sh.methods[m]) != 0) {
      continue;  // a pruned body: mrbbc_user_call raises NoMethodError for it (method_call)
    } else {
      lower_irep(sh, *sh.methods[m], "mrb_m" + std::to_string(id), Kind::Method);
    }
  }
  pblk_lower_entries(sh);  // the second entries of methods given literal blocks (pblk_sites)
  for (std::size_t k = 0; k < sh.classes.size(); ++k) {
    lower_irep(sh, *sh.classes[k], "mrb_k" + std::to_string(k), Kind::Class);
  }
  for (std::size_t b = 0; b < sh.blocks.size(); ++b) {
    lower_irep(sh, *sh.blocks[b], "mrb_b" + std::to_string(g_block_base + static_cast<int>(b)), Kind::Block);
  }
  spec_lower_entries(sh);  // the entries of methods specialized by argument types (spec_call)
  // mrbbc_user_call(id, ret, argv, blk, argc): the runtime calls the program's method number id (an operator, to_s or inspect
  // of an instance of a program class, found on the receiver's class by mrbbc_find_send's rule). One branch per method.
  {
    std::ostringstream uc;
    uc << "(function \"mrbbc_user_call\" (ret void) (params (param %0 \"id\" int)"
       << " (param %1 \"ret\" (ptr (struct \"MV\"))) (param %2 \"argv\" (ptr (struct \"MV\")))"
       << " (param %3 \"blk\" (ptr (struct \"MV\"))) (param %4 \"argc\" long))\n";
    // Program method numbers stay below MRBBC_NATIVE_ID_BASE (mrbrt.h); a native gem's method ids start there.
    if (static_cast<std::size_t>(method_end(sh)) > 16384)
      throw Refused("refused: the program has more than 16384 methods, the first native method id (mrbrt.h)");
    // the branches split the numbers in halves (a call costs log2 of the methods' count of tests: send of a name known at run
    // time and a Method's call take this path); a number outside them is a native method's
    if (sh.user_call_kw) {
      uc << "  (eval (call void &\"mrbbc_user_call_kw\" %0 %1 %2 %3 %4 (const long 0)))\n"
         << "  (return))\n";
    } else {
      int temp = 5;
    std::function<void(std::size_t, std::size_t)> split = [&](std::size_t lo, std::size_t hi) {
      if (options.flat_dispatch || hi - lo <= 4) {
        for (std::size_t m = lo; m < hi; ++m) {
          const std::string hit = "%" + std::to_string(temp++);
          uc << "  (let " << hit << " bool (eq int %0 (const int " << m << ")))\n";
          uc << "  (if " << hit << " (then " << method_call(sh, static_cast<int>(m), "%2", "%1 %2 %3 %4 (const long 0)") << " (return)))\n";
        }
        return;
      }
      const std::size_t mid = lo + (hi - lo) / 2;
      const std::string below = "%" + std::to_string(temp++);
      uc << "  (let " << below << " bool (lt.s int %0 (const int " << mid << ")))\n";
      uc << "  (if " << below << " (then\n";
      split(lo, mid);
      uc << "  ) (else\n";
      split(mid, hi);
      uc << "  ))\n";
    };
    if (!sh.methods.empty()) {
      uc << "  (let %" << temp << " bool (lt.s int %0 (const int " << method_end(sh) << ")))\n";
      uc << "  (if %" << temp++ << " (then\n";
      split(static_cast<std::size_t>(g_method_base), static_cast<std::size_t>(method_end(sh)));
      uc << "  ))\n";
    }
    uc << "  (eval (call void &\"mrbbc_native_user_call\" %0 %1 %2 %3 %4))\n";
    uc << "  (return))\n";
    }
    sh.functions += uc.str();
  }

  // One block dispatch entry for runtime iterators and OP_BLKCALL. The runtime roots the block and argument vector.
  {
    std::ostringstream bc;
    bc << "(function \"mrbbc_user_yield\" (ret void) (params (param %0 \"ret\" (ptr (struct \"MV\")))"
       << " (param %1 \"blk\" (ptr (const (struct \"MV\")))) (param %2 \"argv\" (ptr (struct \"MV\")))"
       << " (param %3 \"argc\" long))\n"
       << "  (let %4 long (call long &\"mrbbc_blk_id\" %1))\n"
       << "  (let %5 (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_blk_frame\" %1))\n"
       << "  (let %6 (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_blk_home\" %1))\n"
       << "  (let %7 (ptr unsigned_char) (call (ptr unsigned_char) &\"mrbbc_blk_disp\" %1))\n";
    // the branches split the block numbers in halves, as mrbbc_user_call's: a yield costs log2 of the blocks' count of tests
    // (each iteration of a runtime iterator comes here), and the call returns
    int temp = 8;
    std::function<void(std::size_t, std::size_t)> split = [&](std::size_t lo, std::size_t hi) {
      if (options.flat_dispatch || hi - lo <= 4) {
        for (std::size_t b = lo; b < hi; ++b) {
          const std::string hit = "%" + std::to_string(temp++);
          bc << "  (let " << hit << " bool (eq long %4 (const long " << b << ")))\n";
          bc << "  (if " << hit << " (then";
          if (sh.heap_blocks.count(static_cast<int>(b)) != 0) bc << " (eval (call void &\"mrbbc_blk_enter\" %1))";
          bc << " (eval (call void &\"mrb_b" << b << "\" %0 %2 %3 %5 %6 %7)) (return)))\n";
        }
        return;
      }
      const std::size_t mid = lo + (hi - lo) / 2;
      const std::string below = "%" + std::to_string(temp++);
      bc << "  (let " << below << " bool (lt.s long %4 (const long " << mid << ")))\n";
      bc << "  (if " << below << " (then\n";
      split(lo, mid);
      bc << "  ) (else\n";
      split(mid, hi);
      bc << "  ))\n";
    };
    if (!sh.blocks.empty())
      split(static_cast<std::size_t>(g_block_base), static_cast<std::size_t>(g_block_base) + sh.blocks.size());
    bc << "  (return))\n";
    sh.functions += bc.str();
  }

  // mrbbc_user_call_kw(id, ret, argv, blk, argc, kw): mrbbc_user_call with the keyword flag of the call (a send of the family
  // with keyword arguments and a name known at run time), one branch per method, the native methods' through
  // mrbbc_native_user_call_kw. Only the lowered code calls it.
  if (sh.user_call_kw) {
    std::ostringstream uc;
    uc << "(function \"mrbbc_user_call_kw\" (ret void) (params (param %0 \"id\" int)"
       << " (param %1 \"ret\" (ptr (struct \"MV\"))) (param %2 \"argv\" (ptr (struct \"MV\")))"
       << " (param %3 \"blk\" (ptr (struct \"MV\"))) (param %4 \"argc\" long) (param %5 \"kw\" long))\n";
    // split in halves, as mrbbc_user_call's branches are
    int temp = 6;
    std::function<void(std::size_t, std::size_t)> split = [&](std::size_t lo, std::size_t hi) {
      if (options.flat_dispatch || hi - lo <= 4) {
        for (std::size_t m = lo; m < hi; ++m) {
          const std::string hit = "%" + std::to_string(temp++);
          uc << "  (let " << hit << " bool (eq int %0 (const int " << m << ")))\n";
          uc << "  (if " << hit << " (then " << method_call(sh, static_cast<int>(m), "%2", "%1 %2 %3 %4 %5") << " (return)))\n";
        }
        return;
      }
      const std::size_t mid = lo + (hi - lo) / 2;
      const std::string below = "%" + std::to_string(temp++);
      uc << "  (let " << below << " bool (lt.s int %0 (const int " << mid << ")))\n";
      uc << "  (if " << below << " (then\n";
      split(lo, mid);
      uc << "  ) (else\n";
      split(mid, hi);
      uc << "  ))\n";
    };
    split(static_cast<std::size_t>(g_method_base), static_cast<std::size_t>(method_end(sh)));
    uc << "  (eval (call void &\"mrbbc_native_user_call_kw\" %0 %1 %2 %3 %4 %5))\n";
    uc << "  (return))\n";
    sh.functions += uc.str();
  }
  if (sh.find_and_call) {
    std::ostringstream fc;
    fc << "(function \"mrbbc_find_and_call\" (ret int) (params (param %0 \"finder\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"blk\" (ptr (struct \"MV\")))"
       << " (param %5 \"sym\" (ptr (const char))) (param %6 \"argc\" long) (param %7 \"kw\" long))\n"
       << "  (let %8 long (and long %0 (const long 9)))\n"
       << "  (let %9 bool (eq long %8 (const long 0)))\n"
       << "  (let %10 int (const int -1))\n"
       << "  (if %9 (then\n"
       << "    (let %11 int (call int &\"mrbbc_find_any\" %3 %5 %6 %7))\n"
       << "    (set %10 %11)\n"
       << "  ) (else\n"
       << "    (let %18 bool (eq long %8 (const long 1)))\n"
       << "    (if %18 (then\n"
       << "      (let %12 int (call int &\"mrbbc_find_send_self\" %1 %3 %5 %6 %7))\n"
       << "      (set %10 %12)\n"
       << "    ) (else\n"
       << "      (let %19 int (call int &\"mrbbc_find\" %1 %5 %6 %7))\n"
       << "      (set %10 %19)))))\n"
       << "  (let %13 bool (ne int %10 (const int -1)))\n"
       << "  (if %13 (then\n"
       << "    (eval (call void &\"mrbbc_user_call_kw\" %10 %2 %3 %4 %6 %7))\n"
       << "  ) (else\n"
       << "    (let %14 long (and long %0 (const long 6)))\n"
       << "    (let %15 bool (eq long %14 (const long 2)))\n"
       << "    (if %15 (then (eval (call void &\"mrbbc_no_method\" %2 %5))))\n"
       << "    (let %16 bool (eq long %14 (const long 4)))\n"
       << "    (if %16 (then (eval (call void &\"mrbbc_send_fail\" %2 %5 (const int 0)))))\n"
       << "    (let %17 bool (eq long %14 (const long 6)))\n"
       << "    (if %17 (then (eval (call void &\"mrbbc_send_fail\" %2 %5 (const int 1)))))\n"
       << "  ))\n"
       << "  (return %10))\n";
    sh.functions += fc.str();
  }
  if (sh.find_and_call_nb) {
    std::ostringstream fc;
    fc << "(function \"mrbbc_find_and_call_nb\" (ret int) (params (param %0 \"meta\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"sym\" (ptr (const char))))\n"
       << "  (slot \"nilb\" (struct \"MV\") " << kV() << " " << kV() << ")\n"
       // nil: the word of nil in the word layouts (of the layout's width), the tag byte kTagNil in the 16-byte one
       << (word_layout() ? "  (store " + wty() + " $\"nilb\" " + wconst(word_of_tag(kTagNil)) + ")\n"
                         : "  (store unsigned_char $\"nilb\" (const unsigned_char " + num(kTagNil) + "))\n")
       << "  (let %5 long (and long %0 (const long 15)))\n"
       << "  (let %6 long (cshr long %0 (const int 6)))\n"
       << "  (let %7 long (and long %6 (const long 15)))\n"
       << "  (let %8 long (cshr long %0 (const int 4)))\n"
       << "  (let %9 long (and long %8 (const long 3)))\n"
       << "  (let %10 int (call int &\"mrbbc_find_and_call\" %5 %1 %2 %3 $\"nilb\" %4 %7 %9))\n"
       // NB_SEND0 (bit 11): no method found runs the builtin (meta >> 12) of dst into dst
       << "  (let %16 long (and long %0 (const long 2048)))\n"
       << "  (let %17 bool (ne long %16 (const long 0)))\n"
       << "  (if %17 (then\n"
       << "    (let %18 bool (lt.s int %10 (const int 0)))\n"
       << "    (if %18 (then\n"
       << "      (let %19 long (cshr long %0 (const int 12)))\n"
       << "      (eval (call void &\"mrbbc_send0\" %2 %2 %19))))))\n"
       // NB_UNWIND (bit 10): the result is whether an exit is pending, not the method found
       << "  (let %11 long (and long %0 (const long 1024)))\n"
       << "  (let %12 bool (ne long %11 (const long 0)))\n"
       << "  (if %12 (then\n"
       << "    (let %13 bool (call bool &\"mrbbc_unwinding\"))\n"
       << "    (let %14 int (const int 0))\n"
       << "    (let %15 int (const int 1))\n"
       << "    (if %13 (then (set %14 %15)))\n"
       << "    (return %14)))\n"
       << "  (return %10))\n";
    sh.functions += fc.str();
  }
  if (sh.find_and_call_blk) {
    std::ostringstream fc;
    fc << "(function \"mrbbc_find_and_call_blk\" (ret int) (params (param %0 \"meta\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"blk\" (ptr (struct \"MV\")))"
       << " (param %5 \"sym\" (ptr (const char))))\n"
       << "  (let %6 long (and long %0 (const long 15)))\n"
       << "  (let %8 long (cshr long %0 (const int 6)))\n"
       << "  (let %9 long (cshr long %0 (const int 4)))\n"
       << "  (let %10 long (and long %9 (const long 3)))\n"
       << "  (let %11 int (call int &\"mrbbc_find_and_call\" %6 %1 %2 %3 %4 %5 %8 %10))\n"
       << "  (return %11))\n";
    sh.functions += fc.str();
  }
  // the names no run-time accessor (nor a define_method of a name the lowering does not see) may take (Shared::shadow), as
  // "\nname\n" for mrbbc_attr_dyn and mrbbc_define_method, now that every call is lowered
  if (sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.dm_dynamic || sh.singleton_alias_dyn) {
    std::string names = "\n";
    for (const std::string &s : sh.shadow) names += s + "\n";
    add_data(sh, "mrbbc_dyn_shadow", names);
  }
  if (sh.param_shapes) param_shapes_data(sh);
  if (sh.sinit_used) esc_sinit_data(sh);
  if (!sh.sym_id_items.empty()) number_sym_ids(sh);
  if (!sh.lit_names.empty()) {
    const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
    sh.data << "(global \"mrbbc_litnames\" (const (array " << sh.lit_names.size() << " (ptr char))) " << sh.lit_names.size() * pb
            << " " << pb << " (static) (init";
    for (std::size_t i = 0; i < sh.lit_names.size(); ++i) sh.data << " (addr " << i * pb << " (ptr char) @\"" << sh.lit_names[i] << "\" 0)";
    sh.data << "))\n";
  }
  emit_i64_exports(sh, options);
  if (options.world_enter) sh.functions = world_enter_hooks(sh.functions);
  std::ostringstream out;
  out << "(ir-module \"" << source_name
      << "\" (layout (short 2) (int 4) (long " << g_pointer_bytes << ") (long_long 8) (pointer " << g_pointer_bytes
      << ") (float 4) (double 8) (long_double " << (g_pointer_bytes == 8 ? 16 : 8) << ")))\n";
  out << "(producer \"mruby-4.0\")\n";
  out << "(abi-type \"MV\" " << kV() << " " << kAlign() << " (memory))\n";
  out << sh.data.str();
  out << sh.functions;
  return out.str();
}

namespace {

// The names kernel_calls_as_self_calls rewrites: Kernel module functions the lowering runs as self calls and whose result
// does not depend on self (p, pp and printf are not lowered as self calls yet).
bool kernel_function(const std::string &name) {
  static const std::set<std::string> names = {"puts",  "print", "putc", "format", "sprintf", "Integer", "Float",
                                              "Array", "Complex", "rand", "srand", "sleep",   "raise",  "fail",
                                              "loop",  "catch", "throw", "exit",   "abort"};
  return names.count(name) != 0;
}

void kernel_scan(const mrb::Irep &irep, std::set<std::string> &defined, bool &kernel_made) {
  for (const mrb::Insn &in : mrb::decode_iseq(irep)) {
    switch (in.op) {
      case mrb::OP_DEF: case mrb::OP_TDEF: case mrb::OP_SDEF:
        defined.insert(sym_at(irep, in.args.at(1), in.pc));
        break;
      case mrb::OP_ALIAS:
        defined.insert(sym_at(irep, in.args.at(0), in.pc));
        break;
      case mrb::OP_MODULE: case mrb::OP_CLASS: case mrb::OP_SETCONST: case mrb::OP_SETMCNST:
        if (sym_at(irep, in.args.at(1), in.pc) == "Kernel") kernel_made = true;
        break;
      default:
        break;
    }
  }
  for (const mrb::Irep &child : irep.reps) kernel_scan(child, defined, kernel_made);
}

std::size_t kernel_rewrite(mrb::Irep &irep, const std::set<std::string> &defined) {
  std::size_t count = 0;
  const std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  for (std::size_t idx = 0; idx < insns.size(); ++idx) {
    const mrb::Insn &in = insns[idx];
    int self_op;
    if (in.op == mrb::OP_SEND) self_op = mrb::OP_SSEND;
    else if (in.op == mrb::OP_SEND0) self_op = mrb::OP_SSEND0;
    else if (in.op == mrb::OP_SENDB) self_op = mrb::OP_SSENDB;
    else continue;
    const std::string &name = sym_at(irep, in.args.at(1), in.pc);
    if (!kernel_function(name) || defined.count(name) != 0) continue;
    const std::uint32_t reg = in.args.at(0);
    // the instruction that last wrote R[reg], with no jump into the code after it (host_const_name's scan)
    bool kernel = false;
    for (std::size_t j = idx; j-- > 0;) {
      const mrb::Insn &w = insns[j];
      if (is_jump_op(w.op)) break;
      if (ext_prefix(w) || w.args.empty() || w.args[0] > reg) continue;
      if (w.args[0] != reg) break;
      bool jumped_into = false;
      for (const mrb::Insn &x : insns) {
        if (!is_jump_op(x.op)) continue;
        const std::uint32_t off = (x.op == mrb::OP_JMP || x.op == mrb::OP_JMPUW) ? x.args.at(0) : x.args.at(1);
        const std::size_t t = jump_target(x, s16(off));
        if (t > w.pc && t <= in.pc) jumped_into = true;
      }
      kernel = !jumped_into && w.op == mrb::OP_GETCONST && sym_at(irep, w.args.at(1), w.pc) == "Kernel";
      break;
    }
    if (!kernel) continue;
    if (in.pc >= irep.iseq.size() || irep.iseq[in.pc] != in.op) continue;  // in.pc is the opcode byte (an EXT is its own)
    irep.iseq[in.pc] = static_cast<std::uint8_t>(self_op);
    ++count;
  }
  for (mrb::Irep &child : irep.reps) count += kernel_rewrite(child, defined);
  return count;
}

}  // namespace

std::size_t kernel_calls_as_self_calls(mrb::Module &module) {
  std::set<std::string> defined;
  bool kernel_made = false;
  kernel_scan(module.root, defined, kernel_made);
  return kernel_made ? 0 : kernel_rewrite(module.root, defined);
}

}  // namespace mrbbc
