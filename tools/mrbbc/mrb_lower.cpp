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
#include "../common/pathb_text.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <numeric>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mrbbc {

namespace {

#include "mrb_lower_irtext.hpp"
#include "mrb_lower_regfacts.hpp"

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
    kMSucc = 91, kMId2name = 92, kMStart = 93, kMToR = 94, kMNumerator = 95, kMDenominator = 96, kMSingletonClassP = 97,
    kMPeek = 98, kMRewind = 99, kMEach = 100, kMNext = 101, kMToStr = 102;
// The one-argument builtins of mrbbc_send1_more and the block methods of mrbbc_blk_misc (enum mrbbc_send1_more, mrbbc_blk_misc).
constexpr int kS1ToI = 0, kS1Count = 1, kS1Take = 2, kS1DeleteAt = 3, kS1Replace = 4, kS1ClockGettime = 5, kS1SliceBang = 6, kS1Cover = 7,
              kS1EachSlice = 8, kS1EachCons = 9, kS1HashDefaultEq = 10, kS1MatchBegin = 11, kS1MatchEnd = 12, kS1MatchOffset = 13,
              kS1AnyP = 14, kS1NoneP = 15, kS1AllP = 16, kS1Div = 17, kS1PopN = 18, kS1Find = 19, kS1HashDefaultProcEq = 20;
constexpr int kBCount = 0, kBNone = 1, kBDeleteIf = 2, kBSort = 3, kBSortBang = 4, kBInject = 5, kBEachCons = 6, kBStep = 7,
              kBEachSlice = 8, kBSub = 9, kBGsub = 10, kBSubBang = 11, kBGsubBang = 12, kBScan = 13, kBZip = 14,
              kBGrep = 15, kBGrepV = 16, kBFill = 17, kBUniq = 18, kBUniqBang = 19, kBReduce = 20, kBPartition = 21,
              kBSortByBang = 22, kBMaxBy = 23, kBMinBy = 24, kBEachPair = 25, kBSum = 26,
              kBEachLine = 27, kBBsearch = 28, kBBsearchIndex = 29;
// The builtins of any argument count of mrbbc_send_more (enum mrbbc_send_more).
constexpr int kXSliceBang = 0, kXRotate = 1, kXRotateBang = 2, kXUnshift = 3, kXUnshiftSplat = 4, kXTr = 5, kXTrBang = 6,
              kXTrS = 7, kXTrSBang = 8, kXZip = 9, kXTranspose = 10, kXExtname = 11, kXBasename = 12, kXSubBang = 13,
              kXGsubBang = 14, kXGrep = 15, kXGrepV = 16, kXFill = 17, kXCpxPolar = 18, kXCpxRect = 19, kXStep = 20,
              kXInject = 21, kXReduce = 22, kXDig = 23, kXAt = 24, kXExcept = 25, kXSlice = 26, kXValuesAt = 27,
              kXNotMatch = 28, kXHasKey = 29, kXMember = 30, kXFlattenBang = 31, kXCompactBang = 32, kXIntersectP = 33,
              kXOneP = 34, kXAllP = 35, kXToHash = 36, kXLines = 37, kXCeil = 38, kXConcat = 39, kXInsert = 40, kXProduct = 41,
              kXReverseBang = 42;
// The mruby core builtins of the Discourse census that no other helper takes (enum mrbbc_core_more): backtrace, exception,
// a blockless reverse_each, clamp, truncate with digits, and select!, keep_if and filter! with a block; and the Enumerable and
// Integer methods of a count, a block or a pattern (core_more_method).
constexpr int kCmBacktrace = 0, kCmException = 1, kCmReverseEach = 2, kCmClamp = 3, kCmTruncate = 4, kCmSelectBang = 5,
              kCmKeepIf = 6, kCmFilterBang = 7, kCmMin = 8, kCmMax = 9, kCmMinmax = 10, kCmMinmaxBy = 11, kCmOneP = 12,
              kCmEachEntry = 13, kCmChunkWhile = 14, kCmCycle = 15, kCmFlatten = 16, kCmFlattenBang = 17, kCmPermutation = 18,
              kCmFdiv = 19, kCmDigits = 20, kCmPow = 21, kCmGcd = 22, kCmLcm = 23, kCmGcdlcm = 24, kCmRemainder = 25,
              kCmPred = 26, kCmNextFloat = 27, kCmPrevFloat = 28, kCmAssoc = 29, kCmRassoc = 30, kCmSum = 31, kCmAnyP = 32,
              kCmFetchValues = 33, kCmTransformKeys = 34, kCmDefaultProc = 35, kCmStore = 36, kCmHex = 37, kCmOct = 38,
              kCmOverlapP = 39, kCmIdentityP = 40, kCmUpto = 41, kCmDownto = 42, kCmPush = 43, kCmMerge = 44,
              kCmMergeBang = 45, kCmRepPerm = 46, kCmRepComb = 47, kCmNoneP = 48, kCmProduce = 49, kCmMapBang = 50,
              kCmEachWithObject = 51, kCmKeywordInitP = 52, kCmStepKw = 53, kCmLines = 54, kCmShiftN = 55, kCmDump = 56,
              kCmByteindex = 57, kCmByterindex = 58, kCmSingletonMethods = 59, kCmDefault = 60, kCmExcKey = 61, kCmThen = 62;
// The code of a name with n arguments and a block or none, or -1: those whose other counts have a builtin of their own (min,
// one?, flatten, ...) are here only at the counts it does not take.
int core_more_method(const std::string &name, unsigned n, bool has_blk) {
  static const struct {
    const char *name;
    int code;
    char blk;  // 0: without a block, 1: with one, 2: either
    unsigned lo, hi;
  } rows[] = {{"min", kCmMin, 1, 0, 1}, {"min", kCmMin, 0, 1, 1}, {"max", kCmMax, 1, 0, 1}, {"max", kCmMax, 0, 1, 1},
              {"minmax", kCmMinmax, 1, 0, 0}, {"minmax_by", kCmMinmaxBy, 1, 0, 0}, {"one?", kCmOneP, 1, 0, 0},
              {"one?", kCmOneP, 0, 1, 1}, {"each_entry", kCmEachEntry, 2, 0, 0}, {"chunk_while", kCmChunkWhile, 1, 0, 0},
              {"cycle", kCmCycle, 2, 0, 1}, {"flatten", kCmFlatten, 0, 1, 1}, {"flatten!", kCmFlattenBang, 0, 1, 1},
              {"permutation", kCmPermutation, 2, 0, 1}, {"fdiv", kCmFdiv, 0, 1, 1}, {"digits", kCmDigits, 0, 0, 1},
              {"pow", kCmPow, 0, 1, 2}, {"gcd", kCmGcd, 0, 1, 1}, {"lcm", kCmLcm, 0, 1, 1}, {"gcdlcm", kCmGcdlcm, 0, 1, 1},
              {"remainder", kCmRemainder, 0, 1, 1}, {"pred", kCmPred, 0, 0, 0}, {"next_float", kCmNextFloat, 0, 0, 0},
              {"prev_float", kCmPrevFloat, 0, 0, 0}, {"assoc", kCmAssoc, 0, 1, 1}, {"rassoc", kCmRassoc, 0, 1, 1},
              {"sum", kCmSum, 2, 1, 1}, {"any?", kCmAnyP, 1, 1, 1}, {"fetch_values", kCmFetchValues, 2, 0, 14},
              {"transform_keys", kCmTransformKeys, 2, 1, 1}, {"default_proc", kCmDefaultProc, 0, 0, 0},
              {"store", kCmStore, 0, 2, 2}, {"hex", kCmHex, 0, 0, 0}, {"oct", kCmOct, 0, 0, 0},
              {"overlap?", kCmOverlapP, 0, 1, 1}, {"compare_by_identity?", kCmIdentityP, 0, 0, 0}, {"upto", kCmUpto, 0, 1, 1},
              {"downto", kCmDownto, 0, 1, 1}, {"push", kCmPush, 0, 0, 0}, {"append", kCmPush, 0, 0, 0},
              {"merge", kCmMerge, 2, 0, 0}, {"merge", kCmMerge, 2, 2, 14}, {"merge!", kCmMergeBang, 2, 0, 0},
              {"merge!", kCmMergeBang, 2, 2, 14}, {"update", kCmMergeBang, 2, 0, 0}, {"update", kCmMergeBang, 2, 2, 14},
              {"repeated_permutation", kCmRepPerm, 2, 1, 1}, {"repeated_combination", kCmRepComb, 2, 1, 1},
              {"none?", kCmNoneP, 0, 0, 0}, {"produce", kCmProduce, 2, 0, 1}, {"map!", kCmMapBang, 0, 0, 0},
              {"collect!", kCmMapBang, 0, 0, 0}, {"each_with_object", kCmEachWithObject, 0, 1, 1},
              {"keyword_init?", kCmKeywordInitP, 0, 0, 0}, {"each_line", kCmLines, 0, 1, 1}, {"shift", kCmShiftN, 0, 1, 1},
              {"dump", kCmDump, 0, 0, 0}, {"byteindex", kCmByteindex, 0, 1, 2}, {"byterindex", kCmByterindex, 0, 1, 2},
              {"singleton_methods", kCmSingletonMethods, 0, 0, 0}, {"default", kCmDefault, 0, 0, 0},
              {"key", kCmExcKey, 0, 0, 0}, {"then", kCmThen, 0, 0, 0}, {"yield_self", kCmThen, 0, 0, 0}};
  for (const auto &r : rows) {
    if (name == r.name && n >= r.lo && n <= r.hi && (r.blk == 2 || (r.blk == 1) == has_blk)) return r.code;
  }
  return -1;
}
// The code of a name called with keywords, whose arguments go as one Array with the keywords' Hash last, or -1
int core_more_kw(const std::string &name, unsigned n, bool has_blk) {
  if (n == 15) return -1;
  if (name == "step" && n <= 2) return kCmStepKw;
  if (name == "each_line" && n <= 1 && !has_blk) return kCmLines;
  if (name == "transform_keys" && n == 0) return kCmTransformKeys;
  return -1;
}
// The CRuby core builtins of the Discourse census (enum mrbbc_core_extra; append only).
constexpr int kCxCause = 0, kCxSetBacktrace = 1, kCxBacktraceLocations = 2, kCxFullMessage = 3, kCxLineno = 4, kCxLabel = 5,
              kCxBaseLabel = 6, kCxAbsolutePath = 7, kCxCaller = 8, kCxCallerLocations = 9, kCxCvarGet = 10,
              kCxCvarSet = 11, kCxCvarDefined = 12, kCxCvars = 13, kCxConstSet = 14, kCxRemoveIvar = 15,
              kCxInstanceMethods = 16, kCxPublicInstanceMethods = 17, kCxLazy = 18, kCxForce = 19,
              kCxPrivateInstanceMethods = 20, kCxDeconstruct = 21, kCxDeconstructKeys = 22,
              kCxPatValues = 23, kCxExcept = 24, kCxLastMatch = 25,
              kCxRegexpUnion = 26, kCxRegexpEscape = 27, kCxInstanceVariables = 28,
              kCxRemoveConst = 29, kCxConstants = 30, kCxSingletonMethods = 31, kCxMethods = 32, kCxProtectedInstanceMethods = 33,
              kCxPublicMethods = 34, kCxPrivateMethods = 35, kCxProtectedMethods = 36, kCxErrorInfo = 37, kCxSetErrorInfo = 38,
              kCxResult = 39;
// Kernel#rand and srand, a generator's rand, Random#seed, Array#shuffle, shuffle! and sample (enum mrbbc_random; append only)
constexpr int kRndKernelRand = 0, kRndRand = 1, kRndSrand = 2, kRndSeed = 3, kRndShuffle = 4, kRndShuffleBang = 5,
              kRndSample = 6, kRndKernelSrand = 7;
// The CRuby core builtin of a name and count (kCx*), or -1 (core_extra_method)
int core_extra_method(const std::string &name, unsigned n) {
  if (n == 0 && name == "cause") return kCxCause;
  if (n == 0 && name == "result") return kCxResult;  // StopIteration#result
  if (n == 1 && name == "set_backtrace") return kCxSetBacktrace;
  // (closed_world_prelude.rb's: what an error is about, NameError#name and the like)
  if (n == 1 && name == "__error_info") return kCxErrorInfo;
  if (n == 2 && name == "__set_error_info") return kCxSetErrorInfo;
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
  if (n <= 1 && name == "constants") return kCxConstants;
  if (n == 2 && name == "const_set") return kCxConstSet;
  if (n == 1 && name == "remove_const") return kCxRemoveConst;
  if (n == 1 && name == "remove_instance_variable") return kCxRemoveIvar;
  if (n <= 1 && name == "instance_methods") return kCxInstanceMethods;
  if (n <= 1 && name == "public_instance_methods") return kCxPublicInstanceMethods;
  if (n <= 1 && name == "private_instance_methods") return kCxPrivateInstanceMethods;
  if (n <= 1 && name == "protected_instance_methods") return kCxProtectedInstanceMethods;
  if (n <= 1 && name == "singleton_methods") return kCxSingletonMethods;
  if (n <= 1 && name == "methods") return kCxMethods;
  if (n <= 1 && name == "public_methods") return kCxPublicMethods;
  if (n <= 1 && name == "private_methods") return kCxPrivateMethods;
  if (n <= 1 && name == "protected_methods") return kCxProtectedMethods;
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
  if ((n <= 14 || n == 15) && name == "union") return kCxRegexpUnion;  // (n 15: `union(*patterns)`, the Array is the one argument)
  if (n == 1 && (name == "escape" || name == "quote")) return kCxRegexpEscape;
  if (n == 0 && name == "instance_variables") return kCxInstanceVariables;
  return -1;
}
// The blockless calls a fused with_index or each_with_index follows (enum mrbbc_with_index; with_index_kind).
constexpr int kWiMap = 0, kWiEach = 1, kWiSelect = 2, kWiReject = 3, kWiFilterMap = 4, kWiFlatMap = 5, kWiEachLine = 6;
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
constexpr int kMetaAlias = 0, kMetaModuleFunc = 1, kMetaPrivateClass = 2, kMetaRemove = 3, kMetaUndef = 4;
// The kinds of a class_eval site (mrbbc_eval_blk's kind): class_eval and module_eval (the block gets the receiver), class_exec
// and module_exec (the block gets the call's arguments).
constexpr int kEvalClass = 0, kEvalClassExec = 1;
// The class-or-module reflection builtins (enum mrbbc_mod_query): method_defined? and const_defined?.
constexpr int kModMethodDefined = 0, kModConstDefined = 1, kModPrivateMethodDefined = 2, kModProtectedMethodDefined = 3,
              kModPublicMethodDefined = 4;
// The one-argument reflection methods (enum mrbbc_reflection): is_a? and kind_of?, respond_to? and instance_of?.
constexpr int kRIsA = 0, kRRespondTo = 1, kRInstanceOf = 2;
// The one-argument methods of a Regexp or a MatchData (enum mrbbc_regex): =~, ===, match? and match.
constexpr int kRxMatchOp = 0, kRxEqq = 1, kRxMatchP = 2, kRxMatch = 3, kRxSplatEqq = 4;


// What a function lowers: the main program, a method body (its argv and blk parameters) or a block body (its argv, argc
// and the frame it was made in).
enum class Kind { Main, Method, Block, Class };

std::string num(long long v) { return std::to_string(v); }

// A label of an instruction, by its byte offset in the iseq.
std::string lbl(std::size_t pc) { return "\"pc" + std::to_string(pc) + "\""; }

// Opcode families the analysis passes test alike.
bool is_send(int op) {
  return op == mrb::OP_SEND || op == mrb::OP_SEND0 || op == mrb::OP_SENDB || op == mrb::OP_SSEND || op == mrb::OP_SSEND0 ||
         op == mrb::OP_SSENDB;
}
bool cond_jump(int op) { return op == mrb::OP_JMPIF || op == mrb::OP_JMPNOT || op == mrb::OP_JMPNIL; }
bool is_jump_op(int op) { return op == mrb::OP_JMP || op == mrb::OP_JMPUW || cond_jump(op); }
// Control does not fall through to the next instruction.
bool ends_op(int op) {
  return op == mrb::OP_RETURN || op == mrb::OP_RETURN_BLK || op == mrb::OP_RETSELF || op == mrb::OP_RETNIL ||
         op == mrb::OP_RETTRUE || op == mrb::OP_RETFALSE || op == mrb::OP_BREAK || op == mrb::OP_STOP;
}
bool arith_op(int op) { return op == mrb::OP_ADD || op == mrb::OP_SUB || op == mrb::OP_MUL || op == mrb::OP_DIV; }
bool comparison_op(int op) {
  return op == mrb::OP_EQ || op == mrb::OP_LT || op == mrb::OP_LE || op == mrb::OP_GT || op == mrb::OP_GE;
}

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
// Methods specialized by argument types (spec_call, spec_lower_entries; docs/notes/mrbbc-pathb.md, "Methods specialized by
// argument types"): a method's entries mrb_m<n>_t<k>, each its body lowered with the type facts (TyK) of its parameters
// seeded, made for the facts a call site proves of its arguments.
struct SpecState {
  std::map<const mrb::Irep *, long> bodies;              // spec_body's answers: the required parameters, or -1
  std::map<int, std::vector<std::vector<int>>> variants;  // a method -> its entries' facts, by k
  std::vector<std::pair<int, int>> pending;               // the entries (method, k) to lower
  const mrb::Irep *seed_irep = nullptr;                   // the body being lowered as an entry, and its parameters' facts
  RegFacts seed;
  std::map<const mrb::Irep *, std::vector<std::pair<std::size_t, std::size_t>>> loops;  // spec_loops' answers
  std::size_t insns = 0;                                  // the instructions of the entries made so far
};

// ROW_DISPATCH (mrb_lower_rows.hpp): a predicted row of a constant table (a method's name and its literal arguments), the
// tables by constant path, and the program they are predicted from (evaluated at the first site that asks).
struct RowElem {
  bool sym = false;
  long long i = 0;
  std::string s;
  bool operator<(const RowElem &o) const { return std::tie(sym, i, s) < std::tie(o.sym, o.i, o.s); }
};
struct RowTable {
  std::vector<int> arm_of;                 // an index's row in arms, -1 for an index with none
  std::vector<std::vector<RowElem>> arms;  // the distinct rows
};
// ROW_ENTRY: a method a row's arm calls, lowered again with its row's Symbol arguments predicted (mrb_m<n>_t<kRowEntryBase + e>)
struct RowEntry {
  int m = 0;
  std::vector<std::string> syms;  // a parameter's predicted Symbol, "" for one with none
};
struct RowState {
  const mrb::Irep *root = nullptr;
  bool made = false;
  std::map<std::string, RowTable> tables;
  std::vector<RowEntry> entries;
  std::size_t insns = 0;                                // the instructions of the entries made so far
  const mrb::Irep *seed_irep = nullptr;                 // the body being lowered as an entry, and its predicted arguments
  std::vector<std::string> seed;
};
constexpr int kRowEntryBase = 1000;
constexpr std::size_t kRowBudget = 20000;   // the instructions of all the entries
constexpr std::size_t kRowIndexMax = 1024;  // the elements of a table
constexpr std::size_t kRowArmMax = 256;     // its distinct rows
constexpr std::size_t kRowLenMax = 8;       // a row's elements

// Every FROM in the text as TO, in one pass: a replace in place moves the rest of the text, the whole program's functions, each time.
void replace_all(std::string &text, const std::string &from, const std::string &to) {
  std::size_t at = text.find(from);
  if (at == std::string::npos) return;
  std::string out;
  out.reserve(text.size());
  std::size_t done = 0;
  for (; at != std::string::npos; at = text.find(from, done)) {
    out.append(text, done, at - done);
    out += to;
    done = at + from.size();
  }
  out.append(text, done, std::string::npos);
  text = std::move(out);
}

// The classes of the program by cref: those whose body includes, prepends or extends a module, the superclasses that the openings of
// each name, and the crefs by their last name; `made` is the sizes of the tables it was made from.
struct ClassIndex {
  std::array<std::size_t, 3> made{};
  std::array<std::size_t, 2> modules_made{};  // (core_mixin_scope's: of module_bodies and lexical)
  std::set<std::string> modules;
  std::set<std::string> mixins;
  std::map<std::string, std::set<std::string>> supers, by_last;
};

// The state shared by the functions of a module: the data items (string literals and symbol names), the methods (the
// child ireps that a TDEF defines) and the blocks (the child ireps that a BLOCK makes), numbered in the order they are
// found, the names the program defines, and the function definitions written so far.
struct Shared {
  // CALL_INLINE (emit_inline_call): a method number -> its decoded, eligible straight-line body (InlCallee), or the number
  // known not to be a candidate (inl_no)
  struct InlCallee {
    const mrb::Irep *body = nullptr;
    std::vector<mrb::Insn> insns;
    long len = 0;
  };
  std::map<int, InlCallee> inl_ok;
  // OWN_MATCH (match_plan): what a body and its blocks do with the last match, kMatchReads and kMatchSets
  std::map<const mrb::Irep *, int> match_uses;
  std::set<int> inl_no;
  std::map<int, bool> no_unwind_cache;
  std::map<std::string, bool> no_unwind_name_cache;
  std::map<int, std::string> acc_owners;
  // --world-methods: the instance ancestors the boot recorded for each named class (the class first, in method-resolution order).
  // has_world says the table was given; then the chain of an owner is this one, not the program's superclasses.
  std::set<const mrb::Irep *> singleton_bodies;  // the method bodies of def self.name (SDEF): self is the class, not an instance
  const mrb::Irep *root_irep = nullptr;
  std::map<std::string, std::size_t> top_def_pc;            // guaranteed-executed top-level TDEF pc in root_irep
  std::map<const mrb::Irep *, std::size_t> root_block_pc;   // earliest creation pc in root_irep for blocks owned by root_irep
  std::map<std::string, std::vector<std::string>> world_chain;
  bool has_world = false;
  std::set<const mrb::Irep *> pruned;            // the method bodies --prune-uncalled leaves out (prune_uncalled_bodies)
  std::set<std::string> native_names;
  int consts_by_name = -1;                     // const_names_read's answer (-1: not asked)
  std::set<std::string> dropped_names;         // --no-sym-names: the name strings' items number_sym_ids left out of the table
  std::set<std::string> str_sym_names;         // --no-sym-names: names whose C string mrbbc_symtab still keeps
  std::set<std::string> keep_names;            // the native methods' names (LowerOptions::native_methods)
  std::unique_ptr<GemLayers> gems;               // the mrbgem layers when a gem is out (LowerOptions::without_gems)
  std::set<std::string> program_syms;            // every symbol of the module's ireps (gem layers: names for dynamic sends)
  const std::vector<std::string> *dbg_filenames = nullptr;
  // --source-positions: the labels of the frames (bt_prepare): "<main>", "<class>", "block", then each method name; a
  // label's index (from 1) goes above the file index in a frame's line register, the labels after the file names in the
  // frame's name blob (mrbbc_source_positions)
  std::vector<std::string> bt_labels;
  std::string position_names;  // the data item of the file names and labels (root_frame), once it is written
  mutable ClassIndex class_index;  // (class_index)
  std::map<std::string, int> bt_index;
  std::vector<std::string> def_names;            // parallel tables for mrbbc_def_table_slice
  std::map<std::string, std::size_t> symtab_at;  // --sym-ids: a name item's index in mrbbc_symtab (number_sym_ids)
  std::string def_info;
  // DEF_ROM: the def tables whose run is a node of the static data (def_rom_data): the site, the list it extends (chain), the
  // visibility the body has there as far as the lowering sees, and its rows in def_names
  struct DefRomSite {
    const mrb::Irep *irep;
    std::size_t pc;
    std::string chain;
    int vis;
    std::size_t start, n;
    // the rows' visibilities (def_rom_fold): the first split ones vis_lo, the others vis_hi
    int vis_lo = 0, vis_hi = 0;
    std::size_t split = 0;
    std::string self, mode;  // the call's operands (def_rows_call): R0 and the body's mode
    int how = 0;
  };
  std::vector<DefRomSite> def_rom_sites;
  // a `private :a, :b` (public, protected) of literal names in a class body, which def_rom_fold may fold into the runs
  struct VisRomSite {
    const mrb::Irep *irep;
    std::size_t pc;
    int visibility;
    std::vector<std::string> names;
  };
  std::vector<VisRomSite> vis_rom_sites;
  // CONST_ROM: the constants of a literal immediate value (const_rom_word) set where code runs once, each an MConst node of
  // the static data (const_rom_data) linked as def_rom's nodes are: the site, its chain (the class), the name and the value
  struct ConstRomSite {
    const mrb::Irep *irep;
    std::size_t pc;
    std::string chain;
    std::string name;
    std::uint64_t word;
    long obj = -1;  // the value is rom_objs[obj] (a frozen literal, const_rom_object), not word
  };
  std::vector<ConstRomSite> const_rom_sites;
  // CONST_ROM's frozen literal values: an Array or a Hash of immediates (a Symbol by name: its word needs the symbol
  // table) or a String, as a static object (const_rom_data)
  struct RomItem {
    std::uint64_t word = 0;
    std::string sym;  // a Symbol's name, when not empty
    bool str = false;  // a String of bytes: frozen, or one const_rom_strings_kept proves the program leaves as it is
    bool str_frozen = false;
    std::string bytes;
    long sub = -1;  // an Array or a Hash: the item is the object subs[sub] of its parent (ROM_LIT), then rom_objs[sub]
  };
  const mrb::Irep *root = nullptr;                // the program (CONST_ROM's const_rom_strings_kept walks it)
  std::map<std::string, bool> strings_kept;       // const_rom_strings_kept's answers by constant name and kind
  int core_changed = -1;                          // core_methods_changed's answer (-1: not asked yet)
  std::set<std::string> core_def_names;           // the methods defined outside the program's own classes (the same pass)
  struct RomObj {
    int kind;  // 0 Array, 1 Hash (keys and values alternate in items), 2 String
    std::vector<RomItem> items;
    std::string bytes;
    std::vector<RomObj> subs;  // the Arrays and Hashes the items are (ROM_LIT)
  };
  std::vector<RomObj> rom_objs;
  int rom_consts_ok = -1;  // ROM_LIT: whether no constant changes but by its definition (rom_consts_stable), -1 not known yet
  std::map<std::string, std::pair<const mrb::Irep *, std::size_t>> rom_def_at;  // ROM_LIT: a constant's one SETCONST
  IrText data;                       // (data ...) items, written before the functions
  std::map<std::string, std::string> symbols;    // symbol name -> the data item holding its name
  std::map<std::string, int> sym_ids;            // LowerOptions::sym_ids: a name -> its number of first use (sym_arg)
  std::vector<std::string> sym_id_items;          // the data items by number of first use
  int ivar_ics = 0;                              // the inline-cache cells of the ivar sites (ivar_ic)
  std::map<int, std::string> accessor_cells;     // ACCESSOR_CELL: the one cell of each accessor's inlined sites (accessor_ic)
  std::map<const mrb::Irep *, int> method_ids;   // a method body -> its number (the function mrb_m<number>)
  std::vector<const mrb::Irep *> methods;        // the method bodies by number
  std::map<const mrb::Irep *, unsigned> multi_ret;  // multi_ret's answers (0: not such a body)
  std::map<const mrb::Irep *, bool> flt_ret;        // flt_ret's answers
  std::map<const mrb::Irep *, VargsBody> vargs;  // vargs_body's answers
  PblkState pb;                                  // blocks given to program methods (pblk_prepare)
  SpecState spec;                                // methods specialized by argument types (spec_call)
  RowState rows;                                 // the predicted rows of constant tables (ROW_DISPATCH)
  std::set<const mrb::Irep *> instance_defs;     // instance methods declared directly in a class body
  std::map<const mrb::Irep *, std::string> method_names;  // a method body -> the name its TDEF gives (SUPER has no name operand)
  // A body's lexical class scope (cref), as "Outer::Inner" ("" at the top level): a class body's own name, and the scope
  // its methods and blocks are defined in. An unqualified constant reads the scopes innermost first (mrbbc_getconst_lex).
  std::unordered_map<const mrb::Irep *, std::string> lexical;
  // SCOPE_BODY: in a program that names remove_const a class of a scope's name may not be the one the code's body opened. The
  // chain of an irep is its enclosing class bodies' numbers, innermost first ("^" before one: its singleton class), or empty.
  bool scope_bodies = false;
  std::unordered_map<const mrb::Irep *, std::string> scope_chain;
  std::vector<std::pair<std::string, std::string>> aliases;  // alias name -> original name (ALIAS)
  std::set<std::string> block_given_names;  // the names an alias of Kernel#block_given? has (OpenStruct's block_given!)
  std::map<std::string, std::vector<int>> methods_named;  // a name -> the numbers of the method bodies its TDEFs give
  // direct_static_prepare: what could subclass a class, or bind a name other than its one definition
  bool static_mixins = false;                    // LowerOptions::static_mixins
  bool direct_disabled = false;                 // a refinement, prepend, extend, eval, or a removal of a method by name
  bool direct_mixin_only = false;               // direct_disabled by prepend, extend or a block eval alone (sole_self_target)
  bool direct_pure_mixin_only = false;          // direct_disabled by prepend or extend alone (no eval or singleton_class)
  std::set<std::string> module_defined_names;   // instance method names defined in any module body, class_block, or non-class scope
  bool visibility_all = false;                  // bare private/protected at top level or dynamic visibility call
  std::set<std::string> visibility_scopes;      // class/module scopes that call bare private/protected/module_function
  std::set<std::string> visibility_names;       // method names passed as symbols to private/protected/etc.
  // RECV_GUARD's visibility, per method: the (scope, name) a bare private/protected/module_function of the scope's body hides,
  // and the scopes where that is not straight-line code of one class body.
  std::set<std::pair<std::string, std::string>> hidden_methods;
  std::set<std::string> visibility_complex;
  // --native-owner: the class names the natives' sources mention; empty when not given (every class may have any native name)
  std::set<std::string> native_owners;
  std::set<std::string> direct_no_subclass;     // the last name of a superclass or a module (a class of it may have a subclass)
  std::set<std::string> direct_no_bind;         // a name an alias makes
  // The accessors attr_reader, attr_writer and attr_accessor define (attr_methods): a method number whose sh.methods entry
  // is nullptr -> its instance variable and whether it is the writer; and the methods each such call defines, by its site
  // (the class body and the pc), as (name, number, writer).
  std::map<int, std::pair<std::string, bool>> accessors;
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::tuple<std::string, int, bool>>> attr_sites;
  // the Struct.new calls of literal member names, by their site: each member's name and the numbers of its reader and writer
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::tuple<std::string, int, int>>> struct_sites;
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> struct_kwinit;  // the ones with keyword_init: (struct_names)
  // PACKED_STRUCT: the Struct.packed sites (packed_names), which are struct_sites too: each member's type code
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<int>> struct_packed;
  // PACKED_DIRECT: a packed member's accessor (its method number): its site's index in mrbbc_pkcls (packed_index), the member's
  // offset in the bytes and its type code
  struct PackedMember { std::size_t site; long off; int kind; };
  std::map<int, PackedMember> packed_acc;
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::size_t> packed_index;
  std::vector<long> packed_size;  // by packed_index: the bytes of a record
  std::set<int> struct_acc;  // the accessors of every struct_sites site
  // Class.new(superclass) { ... } and Struct.new(:a, ...) { ... } with a literal block, by their site (class_exec_site), and
  // those blocks (class blocks): the runtime runs one with the new class as self, as CRuby's class_eval of the block does, so
  // a def in it defines a method of the class, and a bare private, protected or public sets its default visibility
  std::set<std::pair<const mrb::Irep *, std::size_t>> class_exec_sites, struct_dyn_sites;
  // sends of union, escape and quote whose receiver is the constant Regexp (regexp_class_send): Regexp.union and
  // Regexp.escape (mrbbc_core_extra); any other receiver's (Array#union, CGI.escape) is an ordinary call
  std::set<std::pair<const mrb::Irep *, std::size_t>> regexp_class_sites;
  std::set<const mrb::Irep *> class_blocks;
  // the literal blocks of instance_eval and instance_exec calls (a receiver's or self's), by the call's name: a def in one
  // is a singleton method of self, the receiver (CRuby's cref there is the receiver's singleton class), when the program
  // defines no method of the call's name
  std::unordered_map<const mrb::Irep *, std::string> instance_blocks;
  // to_enum(:m, args).each { ... } and enum_for (enum_each_site): the each call, by its site -> the argument vector of the
  // to_enum call (a slot of the function, set at the to_enum) and its count
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::pair<std::string, std::string>> enum_each;
  // the sites of enum_each whose consumer is a map (mrbbc_enum_map)
  std::set<std::pair<const mrb::Irep *, std::size_t>> enum_map;
  // MRBBC_LOWER_LENIENT: the refusals an earlier pass found (by instruction), which the lowering of the instruction raises again
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::string> lenient_why;
  // Data.define(:a, ...) of literal members (data_names), by its site: each member's name and its reader's number; its
  // literal block, if any, is a class block too
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::vector<std::pair<std::string, int>>> data_sites;
  // X.class_eval { }, module_eval, class_exec, module_exec of a program class or module (a constant a CLASS or MODULE names,
  // or one a Class.new, Module.new, Struct.new or Data.define site sets) or of self in a class body or a class block, with a
  // literal block (eval_block_site): the site and its kind (kEval*). The block is a class block.
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> eval_sites;
  // Candidates are collected before their children, so resolution can prove that a block's self is a class.
  struct EvalCandidate {
    const mrb::Irep *caller;
    std::size_t pc;
    const mrb::Irep *block;
    int kind;
    std::string receiver;  // Empty for self, "?" for a value known only at run time, otherwise a constant's name.
    std::string name;
    bool needs_class_self;
  };
  std::vector<EvalCandidate> eval_candidates;
  std::set<const mrb::Irep *> hash_subclass_bodies;  // the bodies of `class X < Hash` and `< Array` (core_class_scope)
  // Owner facts recorded by collect, for report_refusals' owner lines (--report-owners): the class body whose TDEF gives each
  // method body, and each class body's superclass ("" for none, "?" when it is not a constant or nil)
  std::map<const mrb::Irep *, const mrb::Irep *> method_class;
  std::map<const mrb::Irep *, std::set<std::string>> class_defined;  // instance defs & attr_* defined in a class body
  std::map<const mrb::Irep *, std::string> class_super;
  std::set<const mrb::Irep *> mixin_bodies;  // the class bodies that include, prepend or extend (owner_chain_clear)
  std::set<const mrb::Irep *> module_bodies;  // the module bodies (a module is in no superclass chain: may_inherit)
  // Lazy indices for may_inherit, owner_chain_clear and world_owner_clear (built once after collect).
  struct OwnerChainIndex {
    bool built = false;
    std::unordered_set<std::string> module_crefs;
    std::unordered_map<std::string, std::pair<std::string, bool>> cref_super;     // cref -> (super, conflict)
    std::unordered_map<std::string, std::vector<std::string>> crefs_by_last;      // last segment -> unique non-"?" crefs
    std::unordered_set<std::string> alias_first;
    std::unordered_map<std::string, std::vector<std::string>> method_name_crefs;  // name -> unique sclass_base(cref)
    std::unordered_map<std::string, std::vector<std::string>> dm_exact;           // non-wildcard define_method name -> crefs
    std::vector<std::pair<std::string, std::string>> dm_wildcards;                // wildcard define_method (cref, pattern)
    std::unordered_map<std::string, std::pair<int, std::string>> super_resolve;   // super -> (0/1/2 matches, single cref)
    std::unordered_map<std::string, std::unordered_map<std::string, bool>> clear_cache;
  };
  mutable OwnerChainIndex owner_idx;
  // whether the program defines a hook that the definition of a method runs
  bool def_hooks() const { return defined.count("method_added") != 0 || defined.count("singleton_method_added") != 0; }
  std::set<std::string> struct_factories, not_factories;  // of type_paths: `class X < Struct`, and those that may be something else
  std::set<std::string> type_paths;  // the same with SETCONSTs of any value, by full name (collect_type_paths)
  std::set<std::string> type_names;  // the classes and modules the program makes (CLASS, MODULE, and constants of the above)
  // obj.singleton_class.alias_method(new, old) and singleton_class.alias_method(new, old) (singleton_alias_site): the
  // singleton_class calls, which leave obj in their register, and the alias_method calls, an alias among obj's singleton
  // methods of names known at run time (mrbbc_alias_singleton_dyn), by their sites
  std::set<std::pair<const mrb::Irep *, std::size_t>> singleton_class_sites, singleton_alias_sites;
  // each singleton_class_sites entry with the call it pairs with (its irep and pc) and that call's name (prune_singleton_pairs)
  struct SingletonPair {
    const mrb::Irep *irep;
    std::size_t made, call;
    std::string name;
    const mrb::Irep *block;
  };
  std::vector<SingletonPair> singleton_pairs;
  // the other calls on such a singleton class (singleton_alias_site's kind, kSclRemove, kSclEval, kSclDefine), by their sites
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> singleton_calls;
  bool singleton_alias_dyn = false;
  // UM_PLAIN: the program gives define_method a value as the body (dm_value_body) and calls instance_method (um_source), so the
  // body may be an UnboundMethod of a def: the runtime gives the new name the def's number (mrbbc_um_plain), which makes any
  // number a name's, as singleton_alias_dyn (set with it) says
  bool dm_value_body = false, um_source = false, um_plain = false;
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
  // the lexical scopes of bodies that have a run-time accessor site (a class body's `attr_accessor id` or its `each` block,
  // as names.each { |n| attr_reader n }): the only classes the accessor can be defined on, as itself or a subclass; their
  // ancestors may have one by inheritance or inclusion
  std::set<std::string> dyn_scopes;
  // an attr_* of an explicit receiver (a singleton class value's, `singleton_class.attr_accessor :x`, or a class's) defines a
  // run-time accessor on a class the lowering cannot name: any scope may have one
  bool dyn_any_scope = false;
  // dyn_any_scope for another reason than an attr_* of self in a method: one of another receiver, by a computed send, a
  // Struct's members known at run time, a program's own attr_* (RUNTIME_ACCESSORS refuses these)
  bool dyn_other_scope = false;
  std::set<const mrb::Irep *> dyn_attr_ireps;  // the bodies and blocks with an attr_* of names known at run time (dyn_attr_site)
  bool dyn_attr_send = false;  // a computed send may name attr_reader, attr_writer or attr_accessor (attr_send_site)
  std::set<std::string> shadow;
  std::map<const mrb::Irep *, int> block_ids;    // a block body -> its number (the function mrb_b<number>)
  // the blocks that may run with self set by the caller rather than by the frame that created them: a literal block of a
  // rebinding send (instance_eval, instance_exec, class_eval, class_exec, module_eval, module_exec, define_method,
  // define_singleton_method), and every block nested in such a block. Their self is not the creator's self, so the
  // self-binding proofs may not treat them as methods of their creating class. Calls the rebind whole program is analyzed
  // with pass block_self_prepare; blocks of a program with no rebinding call in the whole text are never marked.
  std::set<const mrb::Irep *> block_unsafe;
  bool block_unsafe_all = false;      // a rebinding send with no literal block: the whole program's blocks are unsafe
  std::vector<const mrb::Irep *> blocks;         // the block bodies by number
  std::vector<const mrb::Irep *> classes;        // the class bodies (the children an EXEC runs) by number (mrb_k<number>)
  std::map<const mrb::Irep *, int> class_ids;    // a class body -> its number
  std::set<const mrb::Irep *> lambda_bodies;     // the bodies of LAMBDA: their RETURN_BLK is a return from the lambda (strict procs)
  // the literal blocks of a call (the BLOCK just before it fills the call's block register): `lambda { }`, and the
  // `define_method(name) { }` and `define_singleton_method(name) { }` calls (the block is the method's body); by the name called,
  // which the program must not define for the block to be that (checked where it is used)
  std::unordered_map<const mrb::Irep *, std::string> literal_block_of;
  std::set<const mrb::Irep *> sclass_bodies;     // the class bodies that a `class << obj` runs: their defs are singleton methods of self
  // the `class << self` bodies of a class (or module) body (SCLASS of a LOADSELF there): their lexical scope is the class's
  // name and "::<<", where their constants live (mrbbc_setconst_singleton; read by mrbbc_getconst_lex)
  std::set<const mrb::Irep *> sclass_self;
  std::set<const mrb::Irep *> top_blocks;        // the block bodies whose home is not a method (the main program or a class body)
  std::set<const mrb::Irep *> main_blocks;       // the block bodies whose home is the main program (a return from one leaves it)
  bool top_return = false;                       // a block of the main program has a RETURN_BLK (the main program takes it)
  bool enumerable = false;                       // the program names Enumerable: enumerable_call
  bool structs = false;                          // the program names Struct, whose methods Enumerable has too
  bool enumerator = false;                       // the program names Enumerator (Enumerator.new(size) { })
  bool enumerator_new = false;                   // inside the other arm of such a new
  bool uses_uri = false;                         // the program reads the constant URI or calls URI(...) (uri_method)
  bool weakref = false;                        // the program names WeakRef: a WeakRef's call of a name is the runtime's (runtime_id)
  std::map<const mrb::Irep *, const mrb::Irep *> block_method;  // a block body -> the method body it is made in (at any depth)
  std::set<const mrb::Irep *> method_blocks;     // the block bodies a method makes directly (their creator is the method)
  std::unordered_map<const mrb::Irep *, int> depth;        // a block body -> the number of blocks it is in (1: made by a non-block)
  std::map<const mrb::Irep *, const mrb::Irep *> creator;  // a block body -> the body whose BLOCK made it (its level-0 frame)
  std::unordered_map<const mrb::Irep *, const mrb::Irep *> frame_owner;  // a block body -> the body whose frame is its %4 (the home: the
                                                 // method, main program or class body its chain of blocks starts in)
  std::set<std::string> defined;                 // the names a TDEF of the program defines
  // `freeze` defined by a class body (def_rom_inert: a literal's freeze is the core's unless one of these is Array, Hash or String's)
  // or by anything else (an alias, an accessor, a top-level def)
  std::set<const mrb::Irep *> freeze_bodies;
  bool freeze_other = false;
  bool fitems = false;  // some function may store an operator's Float in an Array unboxed (Float items of Arrays: fitem_scan)
  std::set<std::string> const_names;             // the constants the program defines (CLASS, MODULE, SETCONST, SETMCNST)
  std::size_t unknown_const_recv = SIZE_MAX;     // the pc of a send whose receiver is a constant the program never defines
  std::string host_const_recv;                  // the host constant (File, Dir, IO, FileUtils, Process, Open3) the send's receiver is, or ""
  std::string host_const_maybe;                 // a host constant's name the receiver is read by, when the program may define it too
  // const_scope_prepare: where the program defines each constant (by last name: the full names, "?" for a place not known),
  // and the last names of the constants that may be an ancestor (a superclass, an include or prepend argument)
  std::map<std::string, std::set<std::string>> const_defs;
  std::set<std::string> ancestor_names;
  bool ancestors_unknown = false;                // a superclass or mixin argument that is not a constant path
  // const_scope_prepare: the full name of the constant each CLASS, MODULE or SETCONST (body, pc) defines ("?": not known), and
  // how many such sites define each full name
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::string> def_site;
  std::map<std::string, int> def_count;
  bool private_constants = false;  // the program calls private_constant: an A::B read must check it
  bool include_calls = false;      // direct_static_prepare: the program calls include (a module may join a core class's chain)
  bool closed_world_consts = false;  // closed_const_prepare ran to its end: no autoload, no const_set or remove_const of a computed name
  std::set<std::string> dyn_consts;  // CONST_NARROW: the names a literal const_set or remove_const gives (const_dynamic)
  std::set<std::string> def_nonclass;  // the constants a SETCONST defines (a CLASS or MODULE only gives a name one class)
  // closed_const_prepare: what each constant the program defines turns into at its reads (an immediate, or a global the definition
  // writes once), by full name; the order the load-time code runs its instructions in
  struct ClosedDef {
    bool eligible = false, imm = false;
    int imm_kind = 0;        // an immediate: 0 an Integer (word), 1 nil, 2 true, 3 false, 4 a Symbol (sym)
    long long word = 0;
    std::string sym;
    std::size_t first = SIZE_MAX;  // the load-order number of the first unconditional definition
    std::string why;         // not eligible: why
  };
  // const_scope_prepare: the superclass of each class the program declares (a constant read by name in the scope of its CLASS: 1; none:
  // 0; Struct.new, Class.new or Data.define: 2; anything else: 3) and each `include` of a class body or the top level
  struct ClassDecl {
    const mrb::Irep *irep = nullptr;
    std::string full, sup;
    int sup_state = 0;
    std::size_t at = 0, sup_at = 0;  // the CLASS, and the instruction that wrote its superclass
  };
  struct IncDecl {
    const mrb::Irep *irep = nullptr;
    std::string cls;
    std::vector<std::string> args;  // "" a constant of the program's own that is not a plain name
  };
  std::vector<ClassDecl> class_decls;
  std::vector<IncDecl> inc_decls;
  bool inc_unknown = false;  // an include or prepend whose receiver, argument count or kind is not a plain `include X` of a body
  std::map<std::string, std::string> super_of;              // closed_const_prepare: class (full) -> superclass (full, or a core name; "" none, "?" not known)
  std::set<std::string> expr_super;                        // the classes with a superclass that is an expression (Class.new(...)) in some class statement, but for a Struct.new
  std::set<std::string> struct_consts;                     // the constants a site sets to the class of a Struct.new of literal members
  std::map<std::string, std::vector<std::string>> incs_of;  // class (full) -> included modules, in order
  std::map<std::string, ClosedDef> closed;
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::size_t> load_seq;
  std::map<std::string, int> cslot_id;  // static_const_prepare: the constant (its full name) -> its slot, for the Lexical and Top reads
  std::set<std::string> in_class;                // the names a TDEF defines in a class body (a method of a class)
  std::set<std::string> top;                     // the names a TDEF defines at the top level (methods of Object)
  std::map<std::string, std::vector<const mrb::Irep *>> top_methods;
  std::string functions;                         // the function definitions, the main program first
  int serial = 0;                                // makes the names of the string data items unique
  // the symbols and strings of the literal runs (lit_run), by their index in the module's table mrbbc_litnames
  std::vector<std::string> lit_names;
  std::map<std::string, int> lit_index;
  std::map<std::string, std::string> sym_cells;  // SYM_IC: a Symbol literal's name -> the cell of its word (sym_word)
  std::set<std::string> sym_cells_made;          // the names whose cell is in the data
  std::map<std::string, std::size_t> sym_cell_at;  // COMPACT: a Symbol literal's name -> its place in mrbbc_symcells (sym_word)
  std::vector<std::string> sym_cell_names;         // and the names in that order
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
  // the constants that a `def C.name` or `class << C` gives singleton methods: an Array literal set to one is made with room for a
  // class of its own (mrbbc_ary_own)
  std::set<std::string> sdef_consts;
  std::set<const mrb::Irep *> const_sdefs;  // the bodies of those `def C.name`: self may be a core value
  std::map<std::pair<const mrb::Irep *, std::size_t>, const mrb::Irep *> dm_sites;
  // a define_method site (class body, pc) whose body is a method of its own: a static def row, not mrbbc_define_method (see
  // static_dm_body); the body is the method (method_ids) and its name is method_names
  std::map<std::pair<const mrb::Irep *, std::size_t>, const mrb::Irep *> static_dm;
  std::set<std::pair<const mrb::Irep *, std::size_t>> static_dm_blocks;  // the BLOCK (pc) of each static site: no closure is made
  std::vector<std::tuple<const mrb::Irep *, std::size_t, const mrb::Irep *, std::string>> dm_candidates;
  std::vector<std::pair<std::string, std::string>> dm_name_candidates;  // (the method's name, define_method or the singleton one)
  bool dm_dynamic = false;
  int case_eq_guard = -1;  // case_eq_guarded's answer
  int own_attr = -1;  // own_attr_call's answer once the plans are made (it walks every method of the program)
  int case_eq_core = -1;  // case_eq_is_core's answer (-1: not asked yet)
  std::map<std::string, bool> core_names;  // core_name's answers
  std::map<std::pair<const mrb::Irep *, unsigned>, unsigned> arg_known, arg_open;  // ARG_USE: a body's parameter -> its ArgUse
  // some class has BasicObject as its superclass: its instances answer no Object/Kernel method (mrbbc_mm_wanted), so a call of one
  // is guarded too (their method_missing's)
  bool basic_object = false;
  // each define_method call's (cref of the class its call runs in, name pattern): the names it may define (name_pattern; "*" when
  // the name is not known). The cref is "?" for a body with none, "" at top level.
  std::vector<std::pair<std::string, std::string>> dm_names;
  // constant arrays of literal symbols/strings (SETCONST/SETMCNST of ARRAY/ARRAY2) for resolving `CONST.each { |m| define_method(m) }`
  std::map<std::string, std::vector<std::string>> const_string_arrays;
  std::set<std::string> const_string_arrays_bad;
  // the constants whose every assignment gives the same frozen String literal (FSTRING right before the SETCONST), and the others
  std::map<std::string, std::string> const_strings;
  std::set<std::string> const_strings_bad;
  // block ireps of `[...].each { |m| ... }` where the receiver array is a literal symbol/string array
  std::map<const mrb::Irep *, std::vector<std::string>> block_each_names;
  // define_method sites whose name uses a parameter of the enclosing method: resolved after collect() if all call sites pass literals
  struct DmParamSite {
    const mrb::Irep *method;
    unsigned param;
    std::string cref;
    std::string pattern;  // '\x01' marks the parameter's position
    std::string call;
  };
  std::vector<DmParamSite> dm_param_sites;
  struct CallArgLiterals {
    bool any_non_literal = false;
    std::vector<std::string> literals;
  };
  std::map<std::pair<std::string, unsigned>, CallArgLiterals> call_arg_literals;
  // a define_method or an alias_method of a name the lowering does not see: a send of a literal name the program does not
  // define looks it up at run time, as a name value (lower_send_family)
  bool dyn_names = false;
  // the methods that a block defines (class_eval, Class.new, refine): their class may be a core one
  std::set<const mrb::Irep *> block_defs;
  // the run-time accessor sites (dyn_attr_site) of a class body, for hint_const_attr_names
  std::vector<std::pair<const mrb::Irep *, std::size_t>> dyn_attr_calls;
  // --trace-reflection (LowerOptions::trace_reflection, trace_reflection_sites): the reflective call sites of the method
  // bodies, by their irep and pc -> the body's method number and the site's path in it ("1.0": the irep is the body's child 1's
  // child 0; "": the body itself)
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::pair<int, std::string>> reflect_sites;
  // a send of the family with keyword arguments and a name known at run time calls the module's mrbbc_user_call_kw
  mutable bool user_call_kw = false;
  mutable bool find_and_call = false;
  mutable bool find_and_call_nb = false;
  mutable bool find_and_call_nb4 = false;
  mutable bool find_and_call_blk = false;
  std::map<std::string, std::string> iter_site_names, iter_site_fns;  // iter_site_call: by the calls of the other path, by name
  mutable bool find_and_call_guard = false;
  bool loaded_used = false;                          // the load's end writes mrbbc_loaded (emit_reopened_words)
  struct GuardRow {
    std::uint32_t meta = 0;
    std::size_t sel_gname = 0;
    std::size_t sel_sym_id = 0;
    bool sel_is_id = false;
    unsigned count = 0;
    std::string arms;
    std::vector<std::pair<std::size_t, std::size_t>> syms;  // (byte offset in arms, a symbol's first-use number)
    std::size_t uses = 0;
  };
  std::string guard_rows;                            // mrbbc_garms' bytes (guard_rows_data)
  std::vector<GuardRow> guard_row_list;              // rows collected by guard_call, sorted hot-first in guard_rows_data
  std::vector<std::string> guard_names;              // mrbbc_gnames: the data items of the rows' names
  std::map<std::string, std::size_t> guard_name_ids;
  std::map<std::string, std::size_t> guard_row_id;   // a row's key -> its index in guard_row_list
  std::vector<std::size_t> sym_final;                // --sym-ids: a first-use number's index (number_sym_ids)
  bool shared_init = false;
  bool new_site = false;     // a new calls mrbbc_new_site
  // a Proc#arity, parameters or lambda? (or Method#arity, parameters) call: the parameter lists of the blocks and the methods
  // are data items (mrbbc_blk_shapes, mrbbc_meth_shapes; param_shapes_data)
  bool param_shapes = false;
  // Objects that do not escape (esc_prepare): the bodies' summaries, the simple initializers by method number, and whether a
  // new site reads their table (mrbbc_sinits, esc_sinit_data)
  std::map<const mrb::Irep *, EscSummary> esc;
  const std::map<std::string, std::size_t> *esc_named = nullptr;  // while esc_prepare runs: the names with a producer, by their count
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
  // Return slots past the last act (sret_more): the news of each body in sret_news whose value is used before the RETURN
  // gives it (the body's plan keeps them on the stack and does not move them at that RETURN)
  std::map<const mrb::Irep *, std::set<std::size_t>> sret_late;
  // Stack objects in blocks (stk_blocks): the block bodies whose news may be stack sites
  std::set<const mrb::Irep *> stk_blocks;
  const mrb::Irep *stk_main = nullptr;  // the main program, whose reps are the bodies it defines (esc_flow)
  std::map<const mrb::Irep *, FltBlk> flt_blk;  // Float block results: flt_blk's answers
  // Float upvars kept in a private box (pvf_all): the locals of each body, and the blocks that give such a local's Float
  std::map<const mrb::Irep *, std::set<std::uint32_t>> pvf;
  std::map<const mrb::Irep *, bool> pvf_ret;
  bool pvf_done = false;
  // Operator methods (opsend_prepare): the names of + - * / that a method body of the program defines with one parameter;
  // ADD .. DIV of those count as guarded calls of the name in esc_flow, and the lowered operator's slow path dispatches
  // them as one (opsend_call)
  std::set<std::string> op_sends;
};

// An open-world module (LowerOptions::module_mode; docs/notes/nfcast-rb.md, "Several modules and run-time definitions"): its
// method and block numbers start at g_method_base and g_block_base, past those of the modules loaded before it into the same
// runtime, a send of a name it does not define is looked up at run time instead of refused, and a method number the lookup
// finds outside its own is another module's (or a native method's), which the runtime's dispatch runs
// (mrbbc_native_user_call). A closed program has both bases 0.
bool g_module_mode = false;
// UM_PLAIN and ATTR_LINK (Options::no_um_plain, attr_link)
bool g_um_plain = true;
struct AttrLink {
  std::string reader, writer;                             // a name the shared def's body calls ("" for any body)
  std::map<std::string, std::set<std::string>> classes;   // a class's full name -> its attributes
};
AttrLink g_attr_link;
std::set<std::pair<const mrb::Irep *, std::size_t>> g_attr_link_sites;  // the self calls ATTR_LINK predicted (counted)
bool g_attr_link_count = false;  // --attr-link-count
bool g_attr_link_pick = false;  // predicted_self_target's last answer was ATTR_LINK's
bool g_const_census_on = false;  // --static-const-report
bool g_static_const = false;     // --static-const (static_const_prepare)
bool g_closed_consts = false;    // --closed-consts (closed_const_prepare)
std::set<std::string> g_closed_host;  // --closed-host=FILE: the host's constants, set after the load and before RPG2k#initialize runs
std::map<std::string, std::string> g_closed_native;  // --closed-native=FILE: a core or host constant that exists when the program starts -> its path ("Rect" is "RGSS::Rect")
// the names CORE_CONSTS added to g_closed_native. Only the class or module itself is known to exist at the start: a
// member the program reads through one (Object::Item, String::LIMIT) may be the program's own, defined later.
std::set<std::string> g_core_const_names;
bool g_closed_native_listed = false;  // --closed-native was given: `A::B` of a listed constant is read at the start too
struct ClosedRes {
  int kind = 0;  // 0 a lookup, 1 an immediate, 2 a global
  int imm_kind = 0;
  long long word = 0;
  std::string sym;
  int gid = -1;
  std::string why;
};
std::set<std::string> g_static_const_only;  // --static-const-only=FILE: the constants (full names) that get a slot, when given
std::string g_static_const_list;  // --static-const-list=FILE: the slot numbers and their constants, one per line
int g_method_base = 0, g_block_base = 0;
constexpr int kNativeIdBase = 1 << 20;  // MRBBC_NATIVE_ID_BASE (mrbrt.h): method numbers are below it
// --source-positions (LowerOptions::source_positions): each function's last register holds the line of its last call, and
// its record of the collector the file and that register's address (MrbbcGCFrame's pos_file and pos_line)
bool g_source_positions = false;
std::string g_coverage_map;
std::map<std::pair<std::string, int>, int> g_cov_sites;
std::vector<std::pair<std::string, int>> g_cov_order;
int cov_site_id(const Shared &sh, std::uint16_t file_idx, int line) {
  if (g_coverage_map.empty() || line <= 0 || sh.dbg_filenames == nullptr || file_idx >= sh.dbg_filenames->size()) return -1;
  const std::string &path = (*sh.dbg_filenames)[file_idx];
  if (path.empty()) return -1;
  auto key = std::make_pair(path, line);
  const auto it = g_cov_sites.find(key);
  if (it != g_cov_sites.end()) return it->second;
  const int id = static_cast<int>(g_cov_order.size());
  g_cov_sites.emplace(key, id);
  g_cov_order.push_back(std::move(key));
  return id;
}
// The number of the next method or block body (its function is mrb_m<number> or mrb_b<number>), and the body of a number.
int next_method_id(const Shared &sh) { return g_method_base + static_cast<int>(sh.methods.size()); }
int next_block_id(const Shared &sh) { return g_block_base + static_cast<int>(sh.blocks.size()); }
int method_end(const Shared &sh) { return next_method_id(sh); }
const mrb::Irep *method_body(const Shared &sh, int id) { return sh.methods[static_cast<std::size_t>(id - g_method_base)]; }
void set_module_options(const LowerOptions &options) {
  g_const_census_on = options.static_const_report;
  g_static_const = options.static_const;
  g_closed_consts = options.closed_consts;
  g_closed_native.clear();
  g_core_const_names.clear();
  g_closed_native_listed = !options.closed_native.empty();
  g_closed_host.clear();
  if (!options.closed_host.empty()) {
    std::ifstream in(options.closed_host);
    if (!in) throw std::runtime_error("cannot read " + options.closed_host);
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line[0] != '#') g_closed_host.insert(line);
    }
  }
  if (!options.closed_native.empty()) {
    std::ifstream in(options.closed_native);
    if (!in) throw std::runtime_error("cannot read " + options.closed_native);
    for (std::string line; std::getline(in, line);) {
      if (line.empty() || line[0] == '#') continue;
      const std::size_t sp = line.find(' ');
      g_closed_native[line.substr(0, sp)] = sp == std::string::npos ? line : line.substr(sp + 1);
    }
  }
  g_static_const_list = options.static_const_list;
  g_static_const_only.clear();
  if (!options.static_const_only.empty()) {
    std::ifstream in(options.static_const_only);
    if (!in) throw std::runtime_error("cannot read " + options.static_const_only);
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line[0] != '#') g_static_const_only.insert(line);
    }
  }
  g_module_mode = options.module_mode;
  g_um_plain = !options.no_um_plain && !options.module_mode;
  g_attr_link = AttrLink{};
  g_attr_link_sites.clear();
  g_attr_link_count = options.attr_link_count;
  if (!options.attr_link.empty() && g_um_plain) {
    std::ifstream in(options.attr_link);
    if (!in) throw std::runtime_error("cannot read " + options.attr_link);
    for (std::string line; std::getline(in, line);) {
      std::istringstream words(line);
      std::string kind, name;
      if (!(words >> kind >> name) || kind[0] == '#') continue;
      if (kind == "reader") g_attr_link.reader = name;
      else if (kind == "writer") g_attr_link.writer = name;
      else if (kind == "class") {
        std::set<std::string> &attrs = g_attr_link.classes[name];
        for (std::string attr; words >> attr;) attrs.insert(attr);
      } else {
        throw std::runtime_error(options.attr_link + ": a line that is no reader, writer or class: " + line);
      }
    }
  }
  g_source_positions = options.source_positions;
  g_coverage_map = options.coverage_map;
  g_cov_sites.clear();
  g_cov_order.clear();
  g_method_base = options.module_mode ? options.method_base : 0;
  g_block_base = options.module_mode ? options.block_base : 0;
  if (g_method_base < 0 || g_block_base < 0 || g_method_base >= kNativeIdBase)
    throw std::runtime_error("the module's method base is 0 to 16383 and its block base not negative");
}

// The state of one function's lowering: the fresh IR register numbers, the body, and the MV slots beyond the frame (their
// names and sizes in bytes). %0 is the ret parameter; a method has %1 the argument vector and %2 the block; a block has
// %1 the argument vector, %2 the argument count, %3 the frame it was made in and %4 its home (the frame of the method a
// `return` in it leaves), and a method has %4 the keyword flag (1 when the call gave keyword arguments). The registers are
// numbered from kFirstReg.
constexpr int kFirstReg = 6;
// Where a block's body binds its parameters when its entry does not (root_frame, BLOCK_ENTER)
constexpr const char *kBlockBindMark = "(block_bind)";
// A method's function takes the count and the keyword flag in one word, %5 = argc << 2 | kw (pack_method_calls), so its
// parameters are four and none is passed on the stack; its body unpacks them into %3 and %4.
constexpr const char *kMethodParams = " (param %1 \"argv\" (ptr (struct \"MV\"))) (param %2 \"blk\" (ptr (struct \"MV\")))"
                                      " (param %5 \"argc_kw\" long)";
// A method's function returns the unwind flag (mrbbc_unwinding's) as it leaves, so a direct call tests that instead of
// calling mrbbc_unwinding after it (fold_direct_unwind). kMethodFlag returns it from a function with no frame of its own.
constexpr const char *kMethodFlag = "  (let %90001 int (call int &\"mrbbc_unwinding\"))\n  (return %90001))\n";
constexpr const char *kMethodCount = "  (let %3 long (cshr long %5 (const int 2)))\n  (let %4 long (and long %5 (const long 3)))\n";
// The deepest block the lowering takes (the runtime's MRBBC_MAX_DEPTH: a closure keeps that many frames), and a block's
// function has %5 the disp array of its closure (the frames of its creators past the first, see mrbbc_block_nested).
long g_max_depth = 16;  // LowerOptions::max_depth
// report_refusals collects here instead of letting the first refusal end the module (nullptr: a refusal is thrown).
std::vector<std::string> *g_report = nullptr;
// The slot a BLOCK passes as its closure: unused, the runtime makes the closure on the heap (mrbbc_block).
// The registers past an irep's nregs that a frame keeps (see lower_irep).
constexpr unsigned kRegSlack = 3;
// Float arguments passed unboxed (spec_farg_*): an argument R[a+pos] of the call being lowered that an operator or a MOVE of
// an unboxed Float local left in the double d (set when flag holds); src is that local (-1: none) and its pair.
struct SpecFarg {
  unsigned pos = 0, reg = 0;
  std::string d, flag;
  int src = -1;
  std::string src_d, src_flag;
};

// The register numbers of a function: the lowering's own from kFirstReg, a rescue region's record at kErrRegs plus its first pc,
// and the text passes' from 95000 and 96000. A function of the largest programs has more registers than fit between them, so each
// goes on in a range of its own.
constexpr int kErrRegs = 80000, kLateRegs = 1000000;
inline std::string err_reg(unsigned begin) {
  return "%" + std::to_string((begin < 15000 ? kErrRegs : 2000000) + static_cast<int>(begin));
}
inline long reg_after(long &reg, long limit, long late) {
  if (reg == limit) reg = late;
  return reg++;
}
// ISA_INLINE: a test of a value's class, x.is_a?(C) or C === x, whose C is known (class_test). kind is the GC kind of the values of
// a core C, kGcSmallInt for Integer, or kClassApart for a class of the program that no String, Array, Hash or Integer is of.
constexpr int kGcHash = 3, kGcSmallInt = -1, kGcSym = -2, kClassApart = 0;
struct ClassTest {
  std::size_t pc = SIZE_MAX;  // the send, SIZE_MAX for none
  int kind = kClassApart;
  bool eqq = false;           // C === x: C is R[a] and x is R[a+1]
  std::size_t get = 0;        // the read of C
  std::string def;            // the constant C is read from
  bool found() const { return pc != SIZE_MAX; }
};

// A register's name, "%" and its number (what "%" + std::to_string(n) gives), made in place: the lowering names one for
// nearly every line it writes.
std::string percent_name(int n) {
  char text[16];
  char *const end = text + sizeof text, *at = end;
  unsigned rest = n < 0 ? 0u - static_cast<unsigned>(n) : static_cast<unsigned>(n);
  do {
    *--at = static_cast<char>('0' + rest % 10);
    rest /= 10;
  } while (rest != 0);
  if (n < 0) *--at = '-';
  *--at = '%';
  return std::string(at, static_cast<std::size_t>(end - at));
}

struct Ctx {
  std::function<std::string(std::size_t)> target;  // the label a jump to a pc uses at the current instruction (its region exits)
  Shared &sh;
  const mrb::Irep &irep;
  Kind kind;
  unsigned nregs;      // the frame's registers: the irep's, and any a TDEF writes past them (see lower_irep)
  std::size_t pc = 0;  // the instruction being lowered
  int bt_label = 0;    // --source-positions: this function's label in Shared::bt_labels (0: none)
  int last_cov_id = -1;
  int vis_guess = 0;   // the value store_int_const last gave $"visibility" (a def_rom site's guess)
  std::string given;   // the IR name of the count of optional parameters a method or a block was given (empty for the others)
  unsigned kdict = 0; // the register of the keyword hash (R(len+1)) of a body with keyword parameters, 0 for none
  // KW_REC: the keyword Hash that emit_kwargs last built: its instruction, where its code is in the body and that code, the
  // argument vector it went to, the register of the first pair and the count of pairs (kw_rec_send)
  std::size_t kw_pc = SIZE_MAX, kw_at = 0;
  std::string kw_code, kw_argv;
  unsigned kw_idx = 0, kw_k = 0;
  // PACKED_ELEM: the send (its pc) whose receiver the GETIDX before it left as the packed array and the index, when the flag
  // is set: the record's address, and the member's accessor (lower_send's prologue)
  std::size_t elem_pc = SIZE_MAX;
  std::size_t checked_pc = SIZE_MAX;  // CORE_RESULTS_CHECK: the send whose check lower_send is inside
  std::string elem_flag, elem_rec;
  int elem_m = -1;
  bool packed_tested = false;  // PACKED_DIRECT: this send's code has tried the packed member's bytes already
  // ITER_RANGE_TEMP: by the pc after a site's SENDB, the register its RANGE left mrbbc_it_begin_range's answer in
  std::map<std::size_t, std::string> range_temp_argc;
  // ATTR_SITE (lower_send): the send being lowered that may take a reader's slot in place, the label behind its code, and,
  // while its lookup's branches are written, the site's cell and its SendIC (the reader branches teach the cell)
  const mrb::Insn *attr_insn = nullptr;
  std::string attr_done, attr_cell, attr_sendic;
  bool attr_used = false;
  // IVAR_DIRECT: the bool the body's guard set (ivar_direct_guard), and the class its family is of; empty for no guard
  std::string ivar_ok, ivar_cref;
  std::string ivar_obj;  // the guard's object, or the runtime's poison object (ivar_direct_guard); empty: sites test ivar_ok
  int fe_inlines = 0;  // the call sites that have a method's fast code as their own (fe_inline)
  // FE_SELF_SITE: the call being lowered has the function's own self, R(0), as its receiver (the plain call on self)
  bool fe_recv_self = false;
  // FE_GATE: the budgets of the function's first call sites with fast code as one word, a bit a site, read once at the
  // function's entry (fe_gate; fe_gate_ok: every bit set where the guard ivar_ok failed), and its cell
  std::string fe_gate, fe_gate_ok, fe_gate_cell;
  long ivar_need = 0;  // the slots the guard ivar_ok found self to have
  // FAST_ENTRY at a call (fe_wrap, fe_inline): the labels the fast code's results go to, which the call's site places behind
  // the call and its test for an unwinding (fe_place_done)
  std::vector<std::string> fe_done;
  bool fe_defer = false;  // (the site places them itself, behind its own test: emit_method_branches leaves them)
  bool heap = false;  // the frame is on the heap (mrbbc_gc_enter_heap, see root_frame): the closures it makes own it
  bool owns = false;  // the function's frame is on the heap: heap of the function itself, and the same in its regions, which run on its frame
  bool frame_in_gcf = false;  // the stack frame is in the slot "gcf", after the record (root_frame's mrbbc_method_enter_bind4)
  bool open_frame = false;  // the frame is on the stack, and a closure may outlive it (iter_open_frame: mrbbc_gc_leave_open)
  int next;            // the next fresh register number, past the frame's registers (set by the constructor)
  unsigned super_ext = 0, super_block = 0;  // super_ext_regs: the first of them (0 for none), and the block's slot
  std::string unwind_to;     // the label a check jumps to in place of it, "" for none (lower_super_core)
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
  // INLINE_COND: the conditional jump right after the call being lowered, for a callee CALL_INLINE lowers here: a return of
  // true, false or nil goes where the jump does (`yes`, `no`), the value stored only where it is read (see icond_site)
  struct InlineCond {
    std::string yes, no;  // labels
    bool yes_live = false, no_live = false, used = false;
    std::size_t pc = 0;  // the call, and its method
    std::string name;
  };
  InlineCond *icond = nullptr;
  bool ints_done = false;  // CMP_DIRECT compared two small integers already: the operator here needs no path for them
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
  // Operator methods (opsend_begin): R[a] + 1 of the ADD .. DIV being lowered whose slow path dispatches the operator as a
  // call (0: none), and the operator's name
  unsigned op_send = 0;
  std::string op_name;
  // Blocks given to program methods (pblk_*): the site of the call being lowered (taken by emit_method_branches) and whether
  // it was; in a second entry, the caller's frame and the block's number read from the record at entry; and the slots of
  // the function that are not roots (the records)
  const PblkSite *pb_site = nullptr;
  bool pb_taken = false;
  std::string pb_frame, pb_id;
  // Methods specialized by argument types (spec_site): the name of the call being lowered and its arguments' facts
  std::string spec_name;
  std::vector<int> spec_tys;
  std::string row_name;                // ROW_ENTRY: the method a row's arm is calling, and its predicted arguments
  std::vector<std::string> row_syms;
  // A typed native's send (typed_direct_prepare): the instruction it is at (SIZE_MAX: none), the symbol of its entry point and
  // the parameter types
  std::size_t typed_pc = SIZE_MAX;
  std::size_t recv_pc = SIZE_MAX;  // the send whose explicit receiver the facts prove an instance of a class (recv_direct_prepare)
  int recv_m = -1;                 // the method number that send binds to with no lookup
  int send_fact = 0;               // the facts' kind of the current send's explicit receiver (recv_direct_prepare)
  int send_maybe = 0;              // NIL_SPLIT: that kind, when the receiver is nil or a value of it (0: no such fact)
  int send_site = 0;               // ARRAY_ELEMS: 1 when the receiver is an Array the flow follows everywhere, 2 a Hash (type_facts)
  const std::vector<RegFacts> *site_regs = nullptr;  // type_facts' sites, by instruction
  const RegFacts *site_facts = nullptr;  // the facts at the current send
  const std::vector<RegFacts> *maybe_facts = nullptr;  // type_facts' maybe, by instruction
  bool no_recv_guard = false;      // RECV_GUARD: lowering the fallback of a guarded send
  bool no_verified = false;        // VERIFIED_DIRECT: lowering the fallback of a checked direct call
  // CORE_FIRST: lowering the arm of a core receiver (no program method of the name is looked up), or the other arm
  bool core_first = false, core_first_rest = false;
  // RECV_GUARD_TABLE: the arms of the send being lowered, which its shared-dispatch call takes through a thunk (guard_thunk)
  std::vector<std::pair<int, std::vector<std::string>>> guard_arms;
  std::size_t new_pc = SIZE_MAX;   // the new whose class the facts prove (recv_direct_prepare): its initialize is bound to new_m
  int new_m = -1;
  int new_kind = -1;               // proved mrbbc_new_kind result (0=program class, 1=Class, 2=Hash, 3=Array), -1=unknown
  bool new_no_init = false;        // proved plain program class with no initialize (n==0, k==0)
  std::string typed_sym;
  std::vector<std::string> typed_params;
  // A typed native's send to an unproven receiver (NATIVE_WRAPPER): the table's owner, whose exact class the receiver must be
  // for the direct call; empty when the receiver is proven (no test) or there is no typed send
  std::string typed_guard;
  // A push or << on an Array of exact class (exact_core_prepare): the instruction it is at (SIZE_MAX: none)
  std::size_t exact_arr_pc = SIZE_MAX;
  ClassTest cls_test;  // ISA_INLINE: the class test that the send being lowered is (class_test)
  // Call facts (call_facts_send_prepare): the send the narrowed arms are for, and the method numbers those arms keep
  const mrb::Insn *cf_insn = nullptr;
  std::set<int> cf_keep;
  // its arguments held unboxed (spec_farg_*), whether emit_method_branches took them and its argument vector; and in an entry
  // that takes Float parameters unboxed, what its leave hands back to the caller (spec_farg_take)
  std::vector<SpecFarg> spec_fargs;
  bool spec_fargs_taken = false;
  std::map<unsigned, std::string> spec_leave;
  std::set<unsigned> spec_boxed;
  IrText body;
  // FRAME_DEAD: the instruction whose label was written last and where the body ended then, and the instructions that
  // wrote nothing behind their label (their code is the next one's: a fused pair)
  std::size_t dead_idx = SIZE_MAX;
  std::streamoff dead_pos = -1;
  std::set<std::size_t> dead_silent;
  std::vector<std::pair<std::string, std::size_t>> slots;
  // slots of the function that the collector does not read, by name and size (iter_inline's disp, pblk's block records)
  std::vector<std::pair<std::string, std::size_t>> raw_slots;
  // A callee's registers lowered into this frame (inlining): regmap[i] is the slot of the callee's R(i), one entry per
  // register (null: R(i) is slot i)
  const std::vector<unsigned> *regmap = nullptr;

  Ctx(Shared &s, const mrb::Irep &i, Kind k, unsigned frame_regs)
      : sh(s), irep(i), kind(k), nregs(frame_regs), next(kFirstReg + static_cast<int>(frame_regs)) {
    if (g_source_positions) {  // (every Ctx of the function, the regions' too, names it the same)
      const auto name = sh.method_names.find(&i);
      const auto at = sh.bt_index.find(k == Kind::Main ? "<main>" : k == Kind::Class ? "<class>" : name == sh.method_names.end() ? "block" : name->second);
      bt_label = at == sh.bt_index.end() ? 0 : at->second;
    }
  }

  void add_slot(const std::string &name, std::size_t bytes) { slots.emplace_back(name, bytes); }
  std::string fresh() { return percent_name(number()); }
  int number() {
    if (next == kErrRegs) next = kLateRegs;
    return next++;
  }
  // a name unique in the function, for the slots of a call that is lowered more than once (the candidates of a dynamic name)
  std::string uniq() { return "u" + std::to_string(number()); }
  void line(const std::string &s) {
    if (g_report == nullptr) body.line(s);
  }
  std::string last_site;  // the text of the last emit_block_site

  // The address of R(i): the frame's slot i, defined by the prologue as the register kFirstReg + i (the emitter names
  // registers by number only), checked against the irep's register count. With a register map (inlining), R(i) is the
  // frame's slot regmap[i], unchecked: a callee may name more registers than the caller.
  std::string reg(unsigned i) const {
    if (regmap != nullptr) { i = (*regmap)[i]; return percent_name(kFirstReg + static_cast<int>(i)); }
    if (i >= nregs) {
      throw std::runtime_error("malformed: register R(" + std::to_string(i) + ") at pc " + std::to_string(pc) +
                               " is past the frame's " + std::to_string(nregs) + " registers");
    }
    return percent_name(kFirstReg + static_cast<int>(i));
  }
  // i when name is reg(i), else -1. (With a register map, i is a callee's register: only those the map has are asked,
  // where a caller with more registers than the callee read past the map's end for a name that is no register.)
  int reg_index(const std::string &name) const {
    const unsigned n = regmap != nullptr && regmap->size() < nregs ? static_cast<unsigned>(regmap->size()) : nregs;
    for (unsigned i = 0; i < n; ++i) {
      if (name == reg(i)) return static_cast<int>(i);
    }
    return -1;
  }
};

// Objects that do not escape: the hooks of a call site (esc_send_hook, after the lookup) and of a new (esc_new_fast).
void esc_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, int known = -1);
void esc_core_hook(Ctx &c, const std::string &name, unsigned a, unsigned n);
bool esc_has_site(const Ctx &c);
bool esc_new_fast(Ctx &c, unsigned a, unsigned n, unsigned k);
// Objects kept on the stack: the hook of a call site (stk_send_hook, after the lookup) and the slot of a new (stk_new_rec).
void stk_send_hook(Ctx &c, const std::string &id, const std::string &name, unsigned a, unsigned n, const std::string &argv);
bool stk_has_site(const Ctx &c);
std::string stk_new_rec(Ctx &c, unsigned a, unsigned n);
// Objects a callee makes in its caller's slot: the request of a branch that calls method m (sret_ask)
std::string sret_ask(Ctx &c, int m, const std::string &name);
void sret_setup(Ctx &c, const mrb::Irep &irep);
// Operator methods: the slow path of an operator as a call (opsend_call, from call_binop)
bool opsend_call(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs);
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
// Frame records sized in the target's pointer words, so a 32-bit target does not reserve the 64-bit sizes on its stack.
// gc_frame_slot: the collector's record of a frame (mrbrt.h, MrbbcGCFrame: nine words, which mrbrt.h asserts).
// gcf_frame_offset: where a frame kept in the record's slot starts (root_frame's frame_in_gcf; mrbrt.h's MRBBC_GCF_FRAME_OFFSET,
// the record rounded up to a value), and frame_bytes that frame's size.
std::size_t gcf_frame_offset();
// with source positions, the record's two more words: the file names and the line register's address (pos_file, pos_line)
// --gc-split (mrbrt.h's MRBBC_GC_SPLIT): a frame with no heap frame, open closure list or rescue has the record's first five words only
bool g_gc_split = false;
constexpr int kGcHeaderWords = 5;
// (the header's end: with source positions pos_file and pos_line follow it, before the tail; without --gc-split they are last)
int gc_header_words() { return kGcHeaderWords + (g_source_positions ? 2 : 0); }
int gc_pos_word() { return g_gc_split ? kGcHeaderWords : 9; }
int gc_frame_words(bool tail = true) { return g_gc_split && !tail ? gc_header_words() : g_source_positions ? 11 : 9; }
// Whether a function's body (root_frame's output) uses the record's tail: a heap frame keeps its owner there, an open frame its
// closures, a rescue its errors.
bool frame_needs_tail(const std::string &body) {
  // the names are mrbbc_gc_enter_heap, mrbbc_gc_enter_block, mrbbc_gc_tail, mrbbc_gc_leave_open and mrbbc_error_roots: the
  // body is searched twice, for the four names' common start and for the fifth, and not once for each (a search that skips
  // by the last character's place in the name, where find stops at every 'm' of a body that calls mrbbc_ functions on each line)
  static const std::string_view gc = "mrbbc_gc_", roots = "mrbbc_error_roots";
  static const std::boyer_moore_horspool_searcher<const char *> find_gc(gc.data(), gc.data() + gc.size()),
      find_roots(roots.data(), roots.data() + roots.size());
  const char *const end = body.data() + body.size();
  for (const char *at = body.data(); (at = std::search(at, end, find_gc)) != end; ++at) {
    const std::string_view rest(at + gc.size(), static_cast<std::size_t>(end - at) - gc.size());
    for (const std::string_view name : {std::string_view("enter_heap"), std::string_view("enter_block"), std::string_view("tail"), std::string_view("leave_open")}) {
      if (rest.compare(0, name.size(), name) == 0) return true;
    }
  }
  return std::search(body.data(), end, find_roots) != end;
}
std::string gc_frame_slot(std::size_t frame_bytes = 0, bool tail = true) {
  if (frame_bytes != 0) {
    return "  (slot \"gcf\" (struct \"MV\") " + std::to_string(gcf_frame_offset() + frame_bytes) + " " +
           std::to_string(std::max(g_pointer_bytes, 8)) + ")\n";
  }
  return "  (slot \"gcf\" (struct \"MV\") " + std::to_string(gc_frame_words(tail) * g_pointer_bytes) + " " + std::to_string(g_pointer_bytes) + ")\n";
}
// blk_rec_bytes: a block record's slot in its caller's frame (pblk_sites; mrbrt.h's MRBBC_BLK_REC_BYTES, 80 words at --max-depth=16).
std::size_t blk_rec_bytes() { return static_cast<std::size_t>(48 + 2 * g_max_depth) * static_cast<std::size_t>(g_pointer_bytes); }
bool g_no_ic = false;
int g_call_error_bytes = 352;
bool g_rc_counts = false;  // LowerOptions::rc_counts: a register copy counts the word it stores
bool g_rc_heap = false;    // LowerOptions::rc_heap_counts (or rc_counts): a heap store of the lowered code counts
bool g_shared_dispatch = false;
// the program names ruby2_keywords (or Hash.ruby2_keywords_hash): a method's rest parameter may end in a flagged Hash, which
// a splat call passes as its keywords (r2k_program)
bool g_r2k = false;
bool g_row_dispatch = true;  // ROW_DISPATCH (--no-row-dispatch)
bool g_direct_static_sends = true;  // LowerOptions::direct_static_sends (--no-direct-static-sends turns direct_static_target off)
bool g_visibility_used = false;  // the program names a visibility keyword: explicit calls may hit a private method (type_class_prepare)
// the program loads code it does not compile in (a call of require, require_relative, load or autoload): a name it defines
// nowhere may be the loaded file's, so a self call of one is refused rather than a NoMethodError (type_class_prepare)
bool g_loads_code = false;
const std::vector<TypedNative> *g_typed_natives = nullptr;  // --typed-natives' table
const std::vector<UntypedNative> *g_untyped_natives = nullptr;  // --untyped-natives' table
const std::vector<ModuleNative> *g_module_natives = nullptr;  // --module-natives' table
std::set<std::pair<const mrb::Irep *, std::size_t>> g_direct_sites;  // the sends bound direct, by body and pc (counted)
std::set<std::pair<const mrb::Irep *, std::size_t>> g_verified_sites;  // the self calls made direct behind a lookup check (counted)

bool g_no_flt_inline = false;
// FLONUM (mrbrt.h): in the 8-byte layout most Floats are a word ending in 110, and a Symbol's word is (index << 3) | 2
bool g_flonum = true;
int sym_shift() { return g_flonum ? 3 : 2; }
long long sym_mask() { return g_flonum ? 7 : 3; }
bool g_isa_inline = true;   // ISA_INLINE (class_test, emit_class_test)
bool g_iter_range_step = true;  // ITER_RANGE_STEP (iter_range_step)
bool g_core_consts = true;  // CORE_CONSTS (closed_const_prepare)
bool g_const_narrow = true;  // CONST_NARROW (const_rebind)
bool g_core_first = true;   // CORE_FIRST (core_first_send)
bool g_no_core_natives = false;               // LowerOptions::no_core_natives
std::set<std::string> g_core_first_natives;  // the names CORE_FIRST answered that a native has too
bool g_top_direct = true;   // TOP_DIRECT (top_direct_target)
// ENTER_INLINE (root_frame): a word-layout method with only required parameters binds its common call in its prologue.
bool g_enter_inline = true;
// SEND_IC_INLINE (emit_find_ic): a send site takes its inline cache's hit in place
bool g_send_ic_inline = true;
bool g_iter_range_temp = true;  // ITER_RANGE_TEMP (iter_range_temp)
bool g_flt_round = true;  // FLT_ROUND (fround_kind)
bool g_flow_core_results = true;  // CORE_RESULTS (flow_core_result)
bool g_check_core_results = false;  // CORE_RESULTS_CHECK (--check-core-results)
bool g_unpack_kinds = true;  // UNPACK_KINDS (flow_unpack_kind)
bool g_unpack1_kinds = true;  // UNPACK1_KINDS (flow_unpack1_kind)
bool g_int_iter_drop = true;  // INT_ITER_DROP (flow_int_iter_drops)
bool g_array_new = true;  // ARRAY_NEW (flow_array_new)
bool g_init_free_blocks = true;  // INIT_FREE_BLOCKS (InitWalk)
bool g_flow_map_sites = true;    // MAP_SITES (flow_map_site)
bool g_flow_iter_params = true;  // ITER_PARAMS (flow_yielded_int)
bool g_flow_int_ops = true;      // INT_OPS (flow_int_op)
bool g_flow_nil_arith = true;    // NIL_ARITH (flow_nil_lacks)
bool g_num_short = true;  // NUM_SHORT (LowerOptions::no_num_short)
bool g_attr_site = true;  // ATTR_SITE (LowerOptions::no_attr_site)
bool g_attr_clear = true;  // ATTR_CLEAR (LowerOptions::no_attr_clear)
bool g_fe_self_site = true;  // FE_SELF_SITE (LowerOptions::no_fe_self_site)
bool g_fe_last_write = true;  // FE_LAST_WRITE (LowerOptions::no_fe_last_write)
bool g_attr_self_site = true;  // ATTR_SELF_SITE (LowerOptions::no_attr_self_site)
// CALL_INLINE (emit_inline_call; bc2cpp's tools/bc2cpp/codegen_call_inline.rb): a direct-bound call of a straight-line
// callee is lowered as its body, in the caller's frame
bool g_inline_calls = true;
// RT_DIRECT: the runtime's state the commonest steps touch is read and written by name (mrbbc_rt_*, mrbrt.h): a method's
// frame is linked (ENTER_INLINE) and unlinked (root_frame) in place, a pending exit is a load (emit_unwind_check), and the
// ivar and send cells compare the epoch itself, which starts at 1 so that a zeroed cell never matches
bool g_rt_direct = true;
bool g_blk_rec_wide = true;  // LowerOptions::no_blk_rec_wide off: records at sites in block bodies and in bodies with a catch table (BLK_REC_WIDE)
bool g_kw_rec = true;  // LowerOptions::no_kw_rec off: literal keywords of a compact send are a record (KW_REC)
bool g_blk_rec_dyn = true;  // LowerOptions::no_blk_rec_dyn off: a literal block of a compact send is a record (BLK_REC_DYN)
bool g_frame_reuse = true;  // LowerOptions::no_frame_reuse off: a heap frame is handed back at the function's exit (FRAME_REUSE)
bool g_thread_state = false;  // --thread-state
// A cell that is a cache of one site (an ivar's, a send's, an operator's, a Symbol's): with --thread-state each thread has its
// own, zeroed, so no thread reads a cell another is writing. (A cell that holds a value of the program, a literal's String or
// Float, stays the process's.)
const char *cache_cell_tls() { return g_thread_state ? " (thread)" : ""; }
bool g_fast_entry = true;  // FAST_ENTRY (fast_entry_ir)
bool g_fe_calls = true;   // fast code may be called as a function (fe_function): not under --world-enter
extern std::map<int, std::string> g_fe_fns;
extern std::set<int> g_fe_open;
extern std::set<int> g_fe_writes;
extern std::map<int, unsigned> g_fe_args;
extern std::string g_fe_text;
// the largest frame it unrolls (one store a register); a larger one calls mrbbc_method_enter_bind
constexpr unsigned long kEnterInlineMax = 64;
// MRBBC_SYMTAB_HEAD (mrbrt.h): the indexes a two-byte Thumb movs loads
constexpr std::size_t kSymtabHead = 256;
bool g_no_mul_inline = false;
// --no-slow-rare: no (unlikely) before an operator's call of the runtime (SLOW_RARE)
bool g_slow_rare = true;
// LowerOptions::int_inline_in: the bodies whose operators test for small integers in place
bool g_int_inline_all = true;
std::set<const mrb::Irep *> g_int_inline;
bool int_inline_here(const Ctx &c) { return g_int_inline_all || g_int_inline.count(&c.irep) != 0; }
// COMPACT (--compact, the default for a very large program): a site is a call of the runtime where the lowering would write
// its fast path in place. A send is one call (mrbbc_send_ic: the lookup, the call through the program's dispatcher, the miss
// and the unwind flag), an instance variable's read or write is mrbbc_getiv_ic or mrbbc_setiv_ic, and the inline forms that
// have a switch of their own are off.
bool g_compact = false;
bool g_big_endian = false;  // LowerOptions::big_endian: a word of a String is read byte by byte (emit_str_word)
bool g_case_guard = true;  // CASE_GUARD (--no-case-guard turns it off)
bool g_jump_thread = true;  // LowerOptions::jump_thread
bool g_kw_rebuild_elide = true;  // LowerOptions::kw_rebuild_elide
void elide_kw_rebuild(const mrb::Irep &irep, std::vector<mrb::Insn> &insns);
bool g_cmp_direct = true;   // LowerOptions::cmp_direct (off with COMPACT)
// The program has the closed-world prelude's __utf8_strings: the length and the indices of a String count its characters, which
// only the runtime does (mrbrt.c, str_by_char), so no site reads them from the object.
bool g_utf8_strings = false;
bool g_sym_ids = false;
bool g_strip_symtab = false;
bool g_no_sym_names = false;
bool g_ivar_slot_hints = false;  // LowerOptions::ivar_slot_hints
bool g_ivar_direct = true;       // !LowerOptions::no_ivar_direct
struct IvarFam {  // IVAR_DIRECT: a class's family number and its family's last (see g_ivar_fam)
  int id = 0, hi = 0;
};
bool g_accessor_slot_hints = true;  // LowerOptions::no_accessor_slot_hints
bool g_def_rows3 = false;        // LowerOptions::def_rows3
bool g_def_rom = true;  // DEF_ROM (LowerOptions::no_def_rom)
bool g_const_rom = true;  // CONST_ROM (LowerOptions::no_const_rom; --sym-ids only: a node's name is a static symbol)
// Records a refusal of fname (the method's name when it has one) in report mode, or throws it.
void refuse_or_record(const std::string &fname, const std::string &name, const std::string &why) {
  if (g_report == nullptr) throw Refused(why);
  g_report->push_back(fname + (name.empty() ? "" : " (" + name + ")") + ": " + why);
}
// MRBBC_LOWER_LENIENT=1: see the instruction loop of lower_irep's body (scripts/mrbbc-eval-units.rb discover --interp sets it)
bool lenient_mode() {
  static const bool on = std::getenv("MRBBC_LOWER_LENIENT") != nullptr;
  return on;
}
std::size_t kV() { return static_cast<std::size_t>(g_value_bytes); }
std::string vsize() { return std::to_string(g_value_bytes); }
int kAlign() { return g_value_bytes == 4 ? 4 : 8; }
std::size_t gcf_frame_offset() { return (gc_frame_words(false) * static_cast<std::size_t>(g_pointer_bytes) + kV() - 1) / kV() * kV(); }
bool word_layout() { return g_value_bytes != 16; }
// The count of a value word that a register or a frame slot gets (LowerOptions::rc_counts): a call on the word, to put before
// its store; empty when the lowering does not count.
std::string rc_count(const std::string &v) {
  return g_rc_counts && g_value_bytes != 16 ? "(eval (call void &\"mrbbc_rc_inc_word\" " + v + ")) " : std::string();
}
// The IR type of a word, and the small integers' range (the runtime's SMALL_MIN and SMALL_MAX).
std::string i64ty() { return g_pointer_bytes == 8 ? "long" : "long_long"; }
std::string wty() { return g_value_bytes == 4 ? "int" : i64ty(); }
long long small_max() { return (1LL << (g_value_bytes * 8 - 2)) - 1; }
long long small_min() { return -(1LL << (g_value_bytes * 8 - 2)); }
// The word of a small Integer, (v << 1) | 1: shifted as unsigned (the shift of a negative value is undefined before C++20,
// and the sanitizer's shift check reports it)
long long small_word(long long v) { return static_cast<long long>((static_cast<unsigned long long>(v) << 1) | 1); }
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
// kTyInt any Integer (a small one, a boxed one or a Bignum), kTyFlt a Float, kTyBool true or false, kTyArr/kTyStr/kTyHsh/kTyRng
// an exact instance of Array/String/Hash/Range (a literal, the only producer; see exact_core_prepare). From kTyObj on, a
// program class's instance (ty_inst) or class object (ty_cls), by the class's index in g_fact_classes. 0 (kTyNone) is
// nothing proved.
enum TyK : int {
  kTyNone = 0,
  kTyInt = 1,
  kTySmall = 2,
  kTyFlt = 3,
  kTyBool = 4,
  kTyArr = 5,
  kTyStr = 6,
  kTyHsh = 7,
  kTyRng = 8,
  kTyObj = 10
};
bool ty_can_flt(int k) { return k == kTyNone || k == kTyFlt; }
bool ty_can_int(int k) { return k == kTyNone || k == kTyInt || k == kTySmall; }
bool ty_num(int k) { return k == kTyInt || k == kTySmall || k == kTyFlt; }
// ARRAY_ELEMS: an Array of a literal's site, by its number (kTyArrS + number), inside type_facts_raw and type_flow_prepare
// only: type_facts gives the lowering kTyArr for it. Above every module's kind, below kTyNil.
constexpr int kTyArrS = 1 << 27;
bool ty_is_arrs(int k) { return k >= kTyArrS && k < (1 << 28); }
bool ty_exact_core(int k) {
  return k == kTyInt || k == kTySmall || k == kTyFlt || k == kTyBool || k == kTyArr || k == kTyStr || k == kTyHsh || k == kTyRng ||
         ty_is_arrs(k);
}
// The classes of the receiver-class facts, by scope ("A::B"): a fact names one by its index (type_class_prepare).
std::vector<std::string> g_fact_classes;
int fact_class(const std::string &scope) {
  for (std::size_t i = 0; i < g_fact_classes.size(); ++i) {
    if (g_fact_classes[i] == scope) return static_cast<int>(i);
  }
  g_fact_classes.push_back(scope);
  return static_cast<int>(g_fact_classes.size()) - 1;
}
// A module object's fact (a GETCONST of a module's bare name), by the module's index in g_fact_classes: above every
// class fact, so ty_is_inst/ty_is_cls never take it (`new` and instance sends on a module stay generic).
constexpr int kTyModBase = 1 << 24;
int ty_inst(int id) { return kTyObj + 2 * id; }
int ty_cls(int id) { return kTyObj + 2 * id + 1; }
bool ty_is_inst(int k) { return k >= kTyObj && k < kTyModBase && (k - kTyObj) % 2 == 0; }
bool ty_is_cls(int k) { return k >= kTyObj && k < kTyModBase && (k - kTyObj) % 2 == 1; }
int ty_mod(int id) { return kTyModBase + id; }
// TYPE_FLOW's kinds above every other one, inside type_facts_raw and the pools of type_flow_prepare only: nil, a kind that may
// be nil too (kTyMaybe + the kind), and kTyBot for a value no code reached so far gives (the join's identity).
constexpr int kTyNil = 1 << 28;
constexpr int kTyMaybe = 1 << 29;
constexpr int kTyBot = INT_MIN;
// CLASS_JOIN: a class object that is the class of this index in g_fact_classes or one below it: what two class objects of
// one family join to. Inside type_facts_raw and the pools of type_flow_prepare only, as the kinds above.
constexpr int kTyClsSub = 1 << 26;
int ty_cls_sub(int id) { return kTyClsSub + id; }
bool ty_is_cls_sub(int k) { return k >= kTyClsSub && k < kTyArrS; }
bool ty_is_mod(int k) { return k >= kTyModBase && k < kTyClsSub; }
// An exact instance fact: the value is an instance of exactly this class (Class#new's result while `new` and
// `allocate` are the program's own nowhere), by its index in g_fact_classes, encoded below zero so no other kind
// test takes it. Joins downgrade it to the or-subclass instance fact.
int ty_inst_x(int id) { return -1 - id; }
bool ty_is_inst_x(int k) { return k < 0 && k != kTyBot; }
int inst_x_id(int k) { return -1 - k; }
// The sites whose fact the program proves (type_class_prepare; empty in module mode and when the program may rebind a
// constant or a method at run time): a method body's self, a GETCONST's class object.
std::map<const mrb::Irep *, int> g_self_fact;
// the last names a SETCONST or a `class A::B` gives a class: a body of one may not be of the class its scope spells
std::set<std::string> g_const_set_names;
std::map<std::pair<const mrb::Irep *, std::size_t>, int> g_const_fact;
// GETCONST sites known to resolve to the builtin Class (1), Hash (2), or Array (3) class object.
std::map<std::pair<const mrb::Irep *, std::size_t>, int> g_core_new_const;
// Cross-method pools (CLASS_POOLS: bc2cpp's codegen_class_pools.rb):
// - g_ivar_pool: (class_fact_id, ivar_name) -> joined TyK when all SETIVs agree and initialize assures it before escape.
// - g_const_val_pool: bare constant name -> joined TyK when all SETCONSTs agree.
// - g_global_val_pool: global variable name -> joined TyK when all SETGVs agree and root sets it unconditionally.
// - g_unique_ret_fact: uniquely defined method name -> joined return TyK.
// - g_class_ret_fact: (class_fact_id, method_name) -> joined return TyK.
std::map<std::pair<int, std::string>, int> g_ivar_pool;
std::set<const mrb::Irep *> g_init_ireps;
std::map<std::string, int> g_const_val_pool;
std::map<std::string, int> g_global_val_pool;
std::map<std::string, int> g_unique_ret_fact;
std::map<std::pair<int, std::string>, int> g_class_ret_fact;
// TYPE_FLOW (type_flow_prepare, mrb_lower_type_flow.hpp): the kinds of parameters, instance variables and results over the
// whole program. type_facts_raw reads them; on is false for a program they are not proved for.
struct TypeFlow {
  // METHOD_MISSING: each class whose instances may run the program's, with its ancestors (flow_mm_reach)
  std::vector<std::pair<std::string, std::set<std::string>>> mm_classes;
  bool on = false;
  std::map<const mrb::Irep *, std::vector<int>> params;        // a method body -> its required parameters' kinds
  std::map<const mrb::Irep *, std::map<std::string, int>> kw;  // a method body -> its keyword parameters' kinds, as calls give them
  std::map<const mrb::Irep *, int> block_self;                 // a block of an instance method -> its self
  std::set<const mrb::Irep *> init;                            // the initialize bodies, the methods they call on self, their blocks
  // INIT_HELPERS: a body of init whose reads the walk followed -> the pcs of the GETIVs that may read nil (flow_assured)
  std::map<const mrb::Irep *, std::set<std::size_t>> init_read;
  // COMPUTED_SEND_GUARD: the computed sends (a body, the send's pc) the facts allow for, each with the names its name
  // may be when every load of it is a literal ("" alone: any name), and the methods one of them may select
  std::map<std::pair<const mrb::Irep *, std::size_t>, std::set<std::string>> send_sites;
  std::set<int> sent;
  // (the send_sites that are a `method` of a computed name: the Method takes arguments of any count)
  std::set<std::pair<const mrb::Irep *, std::size_t>> method_sites;
  // RUNTIME_READERS: the classes whose bodies define readers of names known at run time (flow_dyn_readers), and
  // whether writers too (RUNTIME_WRITERS)
  std::set<int> dyn_classes;
  bool dyn_writers = false;
  // IVAR_SET: the classes whose methods store an instance variable of a computed name in self (instance_variable_set)
  std::set<int> ivar_any;
  // (and the sites of one in another receiver, whose classes the fixpoint adds to ivar_any; ivar_all: a receiver of no
  // known class, so no variable of any class has a kind)
  std::set<std::pair<const mrb::Irep *, std::size_t>> ivar_sites;
  bool ivar_all = false;
  std::map<int, int> ret;                                      // a method number -> its result's kind
  std::map<std::string, std::map<int, int>> writes;            // an ivar -> (class id -> what its methods store there)
  std::set<std::string> ivar_none;                             // the ivars that code without a known self stores
  std::set<std::pair<int, std::string>> assured;               // (class id, ivar): set before any other code sees the object
  // UNPACK_KINDS: a constant that is one frozen Array literal -> the SETCONST that makes it, its ARRAY's index there, and the
  // elements' kinds (flow_unpack_prepare)
  struct ConstArray {
    const mrb::Irep *irep;
    std::size_t array, set;
    std::vector<int> elems;
  };
  std::map<std::string, ConstArray> unpack_consts;
  std::vector<std::set<int>> related;                          // a class id -> the ids on its chain, its own and its subclasses'
  std::set<int> covered;                                       // the classes whose instances the program alone makes and handles
  std::map<int, int> owner;                                    // an instance method's or accessor's number -> its class id
  std::map<std::string, bool> bindable;                        // a name -> whether its sends run the program's methods alone
};
TypeFlow g_flow;
bool g_type_flow = true;           // LowerOptions::type_flow
const char *g_flow_off = nullptr;  // why the program has none (flow_refusal)
int g_flow_rounds = 0;
// A nested class a GETMCNST of it proves (type_class_prepare): (base full name, member name) -> the member's full name,
// when A::M is a program class with an exact chain and M is assigned nowhere (A's own M wins over any ancestor's). A
// GETMCNST in type_facts threads a cls fact through it from a class or module base fact.
std::map<std::pair<std::string, std::string>, std::string> g_const_member;
std::map<std::pair<std::string, std::string>, std::string> g_const_member_mod;  // the same for a nested module
// A class's included and prepended modules by full name, in the order the class body lists them (type_class_prepare,
// from sh.mixin_bodies), and the scopes whose mixin list is not statically known (an unresolvable argument or
// receiver, or an include/prepend outside a class body): chain_method_on refuses through them.
std::map<std::string, std::vector<std::string>> g_includes, g_prepends;
std::set<std::string> g_chain_unknown;
bool g_chain_unknown_global = false;
bool g_new_safe = false;  // Class#new of a class object gives an instance of it (type_class_prepare)
bool g_new_exact = false;  // and of exactly that class: neither `new` nor `allocate` is defined, aliased or native anywhere
std::set<std::string> g_reopened;  // full names defined by more than one class/module body (type_class_prepare)
std::set<std::string> g_reopened_after_call;  // subset of g_reopened with an executable send between bodies
// Subset of g_reopened_after_call that cannot use per-method first-body safety (loop, chain, unvisited, or core class).
std::set<std::string> g_reopened_unsafe;
// Reopened classes whose later body calls include/prepend/extend/alias/remove/undef.
std::set<std::string> g_reopened_mixin_later;
// (class_full, method_name) pairs defined unconditionally in the class's first body before any executable send.
std::set<std::pair<std::string, std::string>> g_reopen_first_defs;
// Call facts (call_facts_prepare; bc2cpp's CALL_FACTS, codegen_call_facts.rb): after `x.m1` returns normally, the receiver
// is an instance of the one class that answers m1 (g_cf_answer, a ty_inst), so a later send of m2 on it keeps only the
// arms of the classes on that class's chain (call_facts_send_prepare).
bool g_call_facts = false;
bool g_private_names = true;  // LowerOptions::private_names
bool g_literal_respond_to = false;  // LowerOptions::literal_respond_to
bool g_enumerable_mixin = true;     // LowerOptions::enumerable_mixin
bool g_static_dyn_sends = false;  // static_dyn_computed and the static names table (the runtime's check)
bool g_send_guard = false;       // LowerOptions::send_guard (COMPUTED_SEND_GUARD)
std::map<std::string, int> g_cf_answer;           // m1 -> the ty_inst of its one class K
std::map<int, std::set<std::string>> g_cf_chain;  // a ty_inst -> the crefs on K's chain, K first
std::set<std::string> g_cf_classes;               // the crefs of the program's classes (not modules)
std::map<int, const mrb::Irep *> g_cf_body_of;    // a method number -> its body
// The gate (type_class_prepare): an exact program class's chain, itself first then its superclass's (a core class's is
// kCoreSuper's). g_subclass_unknown: some class the gate refuses, which may be a subclass of any class.
std::map<std::string, std::vector<std::string>> g_class_chain;
bool g_subclass_unknown = false;
// The names that a subclass of Array may answer with the program's method (its own, a module's or an alias), for ary_index_core;
// unknown: the subclasses are not known, so any name the program defines (type_class_prepare).
bool g_ary_sub_unknown = true;
std::set<std::string> g_ary_sub_names;

int ty_inst_join(int a, int b) {
  if (a == b) return a;
  const int ida = (a - kTyObj) / 2, idb = (b - kTyObj) / 2;
  if (ida < 0 || idb < 0 || static_cast<std::size_t>(ida) >= g_fact_classes.size() ||
      static_cast<std::size_t>(idb) >= g_fact_classes.size())
    return static_cast<int>(kTyNone);
  const auto ca = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(ida)]);
  const auto cb = g_class_chain.find(g_fact_classes[static_cast<std::size_t>(idb)]);
  if (ca == g_class_chain.end() || cb == g_class_chain.end()) return static_cast<int>(kTyNone);
  const std::set<std::string> in_b(cb->second.begin(), cb->second.end());
  for (const std::string &s : ca->second) {
    if (in_b.count(s) != 0) return ty_inst(fact_class(s));
  }
  return static_cast<int>(kTyNone);
}

bool ty_has_nil(int k) { return k >= kTyNil; }
int ty_join(int a, int b);
// ARRAY_ELEMS (docs/notes/mrbbc-pathb.md, "Array elements"): what the Arrays of a literal's site hold. A site is one `[...]`
// of the program; the sites whose Arrays may be the same value (two kinds that meet in a join) are one class (parent, a
// union-find), and elem is the join of every value the program stores in an Array of the class. kTyNone: not known, which is
// also what a class is left with (arrs_lose) once one of its Arrays may be somewhere the flow does not follow. The kinds only go
// up, so type_flow_prepare's fixpoint ends; after it nothing changes them (frozen).
struct ArraySites {
  bool on = false, frozen = false;
  std::size_t changed = 0;  // the count of changes (of a round: type_flow_prepare zeroes it)
  std::vector<int> parent, elem;
  std::vector<bool> hash;  // a site of a Hash literal: elem is what its values are (the keys are not followed)
  // a class's Arrays and Hashes of other sites stored in it, which stay followed while nothing reads its elements (shown)
  std::vector<std::vector<int>> inner;
  std::vector<bool> shown;
  // a class one of whose Arrays may be where the flow does not follow it (arrs_lose). One that is not has every use of its
  // Arrays in the flow's view, also when a store of no known kind left elem with nothing.
  std::vector<bool> escaped;
  std::vector<int> st;  // STRUCT_FLOW: the struct class whose instances the site is, or -1 (a literal's)
  std::map<std::pair<const mrb::Irep *, std::size_t>, int> site;
  std::map<const mrb::Irep *, std::vector<std::vector<bool>>> live;  // (type_facts_raw: the registers read later, by instruction)
  // BLOCK_UPVARS: (a block given to a builtin that runs it at once, a register of the body it is in) -> the register's kind
  // at that call, which a GETUPVAR of the block reads; and the registers of a body that some other block may read at any
  // time, which hold no site's Array or Hash
  std::map<std::pair<const mrb::Irep *, std::uint32_t>, int> upval;
  std::set<std::pair<const mrb::Irep *, std::uint32_t>> unsafe_regs;
  // above 0 while a join only works out a fact (flow_result, flow_ivar): a site's Array met with another kind there is not
  // lost by the join. type_flow_prepare's arrives sees to it, which knows what reads the result.
  int quiet = 0;
  // a name an alias makes or copies -> the scopes of those aliases ("*": a body that is no class's or module's own)
  std::map<std::string, std::set<std::string>> alias_scopes;
  // MRBBC_FLOW_STATS: where the flow is (a body, a pc, an opcode's name), and where each class was lost first
  bool stats = false;
  const mrb::Irep *at = nullptr;
  long pc = -1;
  std::string op;
  std::map<int, std::tuple<const mrb::Irep *, long, std::string>> why;
  std::map<int, std::tuple<const mrb::Irep *, long, std::string>> why_escaped;
};
ArraySites g_arrs;
bool g_array_elems = true;  // LowerOptions::array_elems
extern bool g_struct_flow;
int arrs_find(int s) {
  while (g_arrs.parent[static_cast<std::size_t>(s)] != s) {
    const int up = g_arrs.parent[static_cast<std::size_t>(g_arrs.parent[static_cast<std::size_t>(s)])];
    if (!g_arrs.frozen) g_arrs.parent[static_cast<std::size_t>(s)] = up;
    s = g_arrs.parent[static_cast<std::size_t>(s)];
  }
  return s;
}
// The class of a kind (nil or not), or -1
int arrs_class(int k) {
  k = k >= kTyMaybe ? k - kTyMaybe : k;
  return ty_is_arrs(k) ? arrs_find(k - kTyArrS) : -1;
}
// Whether a kind is a site's Hash (else, of a site's kind, an Array), and the plain kind of a site's
bool arrs_is_hash(int k) {
  const int c = arrs_class(k);
  return c >= 0 && g_arrs.hash[static_cast<std::size_t>(c)];
}
int struct_of(int k);               // (mrb_lower_struct_flow.hpp)
void struct_lose_members(int i);
int arrs_plain(int k) {
  // (a struct's instance is nothing to the lowering)
  if (struct_of(k) >= 0) return kTyNone;
  return arrs_is_hash(k) ? kTyHsh : kTyArr;
}
// The kind of the literal at pc of irep (the plain kind once the fixpoint is over: a body lowered again has no site of its own)
int arrs_site(const mrb::Irep &irep, std::size_t pc, bool hash = false) {
  const int plain = hash ? kTyHsh : kTyArr;
  if (!g_arrs.on) return plain;
  const auto it = g_arrs.site.find({&irep, pc});
  if (it != g_arrs.site.end()) return kTyArrS + arrs_find(it->second);
  if (g_arrs.frozen) return plain;
  const int s = static_cast<int>(g_arrs.parent.size());
  g_arrs.parent.push_back(s);
  g_arrs.elem.push_back(kTyBot);
  g_arrs.hash.push_back(hash);
  g_arrs.inner.emplace_back();
  g_arrs.shown.push_back(false);
  g_arrs.escaped.push_back(false);
  g_arrs.st.push_back(-1);
  g_arrs.site[{&irep, pc}] = s;
  return kTyArrS + s;
}
void arrs_lose(int k);
// The elements of k's class are read (or may be): the Arrays and Hashes stored in it are where the flow does not follow them
void arrs_show(int k) {
  const int c = arrs_class(k);
  if (c < 0 || g_arrs.frozen || g_arrs.shown[static_cast<std::size_t>(c)]) return;
  g_arrs.shown[static_cast<std::size_t>(c)] = true;
  ++g_arrs.changed;
  const std::vector<int> held = g_arrs.inner[static_cast<std::size_t>(c)];
  for (const int v : held) arrs_lose(v);
}
// An Array of k's class may be where the flow does not follow it: nothing is known of what any of them holds
void arrs_lose(int k) {
  const int c = arrs_class(k);
  if (c < 0 || g_arrs.frozen) return;
  arrs_show(k);
  if (!g_arrs.escaped[static_cast<std::size_t>(c)]) {
    g_arrs.escaped[static_cast<std::size_t>(c)] = true;
    ++g_arrs.changed;
    if (g_arrs.stats) g_arrs.why_escaped[c] = {g_arrs.at, g_arrs.pc, g_arrs.op};
    if (g_arrs.st[static_cast<std::size_t>(c)] >= 0) struct_lose_members(g_arrs.st[static_cast<std::size_t>(c)]);
  }
  if (g_arrs.elem[static_cast<std::size_t>(c)] == kTyNone) return;
  const int held = g_arrs.elem[static_cast<std::size_t>(c)];
  g_arrs.elem[static_cast<std::size_t>(c)] = kTyNone;
  if (struct_of(held) >= 0) arrs_lose(held);  // (STRUCT_FLOW: the elements are out of view with their Array)
  ++g_arrs.changed;
  if (g_arrs.stats && g_arrs.why.count(c) == 0) g_arrs.why[c] = {g_arrs.at, g_arrs.pc, g_arrs.op};
}
// A value of kind v is stored in an Array of k's class. (An Array in an Array is not followed.)
void arrs_store(int k, int v) {
  const int c = arrs_class(k);
  if (c < 0 || g_arrs.frozen) return;
  if (struct_of(v) >= 0) {
    // (STRUCT_FLOW: an Array of a literal keeps its struct elements' class; a Hash and a struct do not)
    if (g_arrs.hash[static_cast<std::size_t>(c)] || g_arrs.st[static_cast<std::size_t>(c)] >= 0) {
      arrs_lose(v);
      v = kTyNone;
    }
  } else if (arrs_class(v) >= 0) {
    // (kept in the class until its elements are read)
    const int plain = arrs_plain(v);
    if (g_arrs.shown[static_cast<std::size_t>(c)]) {
      arrs_lose(v);
    } else {
      std::vector<int> &held = g_arrs.inner[static_cast<std::size_t>(c)];
      if (std::count(held.begin(), held.end(), kTyArrS + arrs_class(v)) == 0) held.push_back(kTyArrS + arrs_class(v));
    }
    v = plain;
  }
  v = v >= kTyMaybe ? v - kTyMaybe : v == kTyNil ? static_cast<int>(kTyBot) : v;  // (a read may give nil anyway)
  int &e = g_arrs.elem[static_cast<std::size_t>(c)];
  const int was = e;
  const int j = ty_join(was, v);
  // (STRUCT_FLOW: a join that drops a struct's class loses its instances)
  if (struct_of(was) >= 0 && arrs_class(j) != arrs_class(was)) arrs_lose(was);
  if (struct_of(v) >= 0 && arrs_class(j) != arrs_class(v)) arrs_lose(v);
  int &now = g_arrs.elem[static_cast<std::size_t>(c)];
  if (j == now) return;
  now = j;
  ++g_arrs.changed;
  if (g_arrs.stats && j == kTyNone && g_arrs.why.count(c) == 0) g_arrs.why[c] = {g_arrs.at, g_arrs.pc, "(a store of no known kind) " + g_arrs.op};
}
// What a read of one element of an Array of kind k gives: nil, or what was stored (kTyNone: anything)
int arrs_read(int k) {
  const int c = arrs_class(k);
  if (c < 0) return kTyNone;
  const int e = g_arrs.elem[static_cast<std::size_t>(c)];
  if (e == kTyNone) return kTyNone;
  if (e == kTyBot) return kTyNil;
  return kTyMaybe + (e < 0 && e != kTyBot ? kTyObj + 2 * (-1 - e) : e);
}
// The join of two kinds of which one is a site's Array: one class when both are, else the Arrays are lost
int arrs_join(int a, int b) {
  const int ca = arrs_class(a), cb = arrs_class(b);
  if (ca >= 0 && cb >= 0 && g_arrs.hash[static_cast<std::size_t>(ca)] == g_arrs.hash[static_cast<std::size_t>(cb)] &&
      g_arrs.st[static_cast<std::size_t>(ca)] == g_arrs.st[static_cast<std::size_t>(cb)]) {
    if (ca == cb) return kTyArrS + ca;
    if (g_arrs.frozen) return arrs_plain(a);
    const int ea = g_arrs.elem[static_cast<std::size_t>(ca)], eb = g_arrs.elem[static_cast<std::size_t>(cb)];
    const int e = ty_join(ea, eb);
    if (struct_of(ea) >= 0 && arrs_class(e) != arrs_class(ea)) arrs_lose(ea);
    if (struct_of(eb) >= 0 && arrs_class(e) != arrs_class(eb)) arrs_lose(eb);
    g_arrs.parent[static_cast<std::size_t>(cb)] = ca;
    {
      // (what either held, and whether either was read)
      std::vector<int> &into = g_arrs.inner[static_cast<std::size_t>(ca)];
      const std::vector<int> from = g_arrs.inner[static_cast<std::size_t>(cb)];
      into.insert(into.end(), from.begin(), from.end());
      g_arrs.escaped[static_cast<std::size_t>(ca)] = g_arrs.escaped[static_cast<std::size_t>(ca)] || g_arrs.escaped[static_cast<std::size_t>(cb)];
      const bool shown = g_arrs.shown[static_cast<std::size_t>(ca)] || g_arrs.shown[static_cast<std::size_t>(cb)];
      g_arrs.shown[static_cast<std::size_t>(ca)] = false;
      if (shown) arrs_show(kTyArrS + ca);
    }
    if (g_arrs.stats && g_arrs.why.count(cb) != 0 && g_arrs.why.count(ca) == 0) g_arrs.why[ca] = g_arrs.why[cb];
    if (g_arrs.stats && g_arrs.why_escaped.count(cb) != 0 && g_arrs.why_escaped.count(ca) == 0) g_arrs.why_escaped[ca] = g_arrs.why_escaped[cb];
    g_arrs.elem[static_cast<std::size_t>(ca)] = e;
    ++g_arrs.changed;
    return kTyArrS + ca;
  }
  // (a site's and a plain one of its kind are the plain kind)
  const int pa = ca >= 0 ? arrs_plain(a) : a, pb = cb >= 0 ? arrs_plain(b) : b;
  if (g_arrs.quiet == 0) {
    arrs_lose(a);
    arrs_lose(b);
  }
  return pa == pb ? pa : static_cast<int>(kTyNone);
}
// k without nil: kTyBot for nil itself
int ty_strip_nil(int k) { return k >= kTyMaybe ? k - kTyMaybe : k == kTyNil ? kTyBot : k; }
int ty_maybe(int k) {
  if (k == kTyNone || ty_has_nil(k)) return k;
  if (k == kTyBot) return kTyNil;
  return kTyMaybe + (ty_is_inst_x(k) ? ty_inst(inst_x_id(k)) : k);
}
int ty_cls_join(int a, int b);
int ty_join(int a, int b) {
  if (a == b) return a;
  if (a == kTyBot) return b;
  if (b == kTyBot) return a;
  if (ty_has_nil(a) || ty_has_nil(b)) return ty_maybe(ty_join(ty_strip_nil(a), ty_strip_nil(b)));
  if ((a == kTySmall && b == kTyInt) || (a == kTyInt && b == kTySmall)) return static_cast<int>(kTyInt);
  if (ty_is_arrs(a) || ty_is_arrs(b)) return arrs_join(a, b);
  // an exact fact meeting anything weaker (or another class) downgrades to the or-subclass instance fact
  const int ai = ty_is_inst_x(a) ? ty_inst(inst_x_id(a)) : a;
  const int bi = ty_is_inst_x(b) ? ty_inst(inst_x_id(b)) : b;
  if (ty_is_inst(ai) && ty_is_inst(bi)) return ty_inst_join(ai, bi);
  return ty_cls_join(a, b);
}
// The core classes the runtime defines before the program, with their superclass ("" for BasicObject): ClassWorld::NATIVE
// (class_world.rb). A program may reopen one, or name it as a superclass; any other external superclass is refused.
const std::map<std::string, std::string> kCoreSuper = {
    {"BasicObject", ""},       {"Object", "BasicObject"},   {"Module", "Object"},       {"Class", "Module"},
    {"NilClass", "Object"},    {"TrueClass", "Object"},     {"FalseClass", "Object"},   {"Numeric", "Object"},
    {"Integer", "Numeric"},    {"Float", "Numeric"},        {"String", "Object"},       {"Symbol", "Object"},
    {"Array", "Object"},       {"Hash", "Object"},          {"Range", "Object"},        {"Struct", "Object"},
    {"Proc", "Object"},        {"Exception", "Object"},     {"StandardError", "Exception"},
    {"RuntimeError", "StandardError"}, {"Enumerator", "Object"}};

// CLASS_JOIN: two class objects whose classes have a program's class above both (or are one class) join to that class or
// one below it; kTyNone otherwise
int ty_cls_join(int a, int b) {
  auto id = [](int k) { return ty_is_cls(k) ? (k - kTyObj - 1) / 2 : ty_is_cls_sub(k) ? k - kTyClsSub : -1; };
  if (id(a) < 0 || id(b) < 0) return static_cast<int>(kTyNone);
  const int j = ty_inst_join(ty_inst(id(a)), ty_inst(id(b)));
  if (!ty_is_inst(j) || kCoreSuper.count(g_fact_classes.at(static_cast<std::size_t>((j - kTyObj) / 2))) != 0)
    return static_cast<int>(kTyNone);
  return ty_cls_sub((j - kTyObj) / 2);
}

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

// A comparison's truth r goes to dst, then to done. Where the next instruction is the jump on it (cmp, the branch's
// register), each arm sets cmp to its constant and goes to done itself: the jump behind done then has one way from each.
void cmp_give(Ctx &c, const std::string &r, const std::string &dst, const std::string &cmp, const std::string &done) {
  c.line("(if " + r + " (then");
  store_tag(c, dst, kTagTrue);
  if (!cmp.empty()) c.line("(set " + cmp + " (const bool 1)) (goto " + done + ")");
  c.line(") (else");
  store_tag(c, dst, kTagFalse);
  if (!cmp.empty()) c.line("(set " + cmp + " (const bool 0)) (goto " + done + ")");
  c.line("))");
  if (cmp.empty()) c.line("(goto " + done + ")");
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
void emit_symbol(Ctx &c, Shared &sh, const std::string &dst, const std::string &name);
bool emit_closed(Ctx &c, Shared &sh, const ClosedRes &cr, std::uint32_t reg);
void store_int_const(Ctx &c, const std::string &dst, long long v) {
  if (dst == "$\"visibility\"") c.vis_guess = static_cast<int>(v);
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

// --closed-consts: R[reg] = the constant a ClosedRes resolves (an immediate stored, or the global its definition wrote loaded);
// false when the read stays a lookup.
bool emit_closed(Ctx &c, Shared &sh, const ClosedRes &cr, std::uint32_t reg) {
  if (cr.kind == 1) {
    if (cr.imm_kind == 0) {
      store_int_const(c, c.reg(reg), cr.word);
    } else if (cr.imm_kind == 4) {
      emit_symbol(c, sh, c.reg(reg), cr.sym);
    } else {
      const std::string p = c.fresh();
      c.line("(let " + p + " (ptr " + wty() + ") (offset " + c.reg(reg) + " 0))");
      c.line("(store " + wty() + " " + p + " " + wconst(cr.imm_kind == 1 ? 4 : cr.imm_kind == 2 ? 20 : 0) + ")");
    }
    return true;
  }
  if (cr.kind == 2) {
    const std::string p = c.fresh();
    c.line("(let " + p + " (ptr unsigned_char) (offset @\"mrbbc_cslots\" " + std::to_string(static_cast<long>(cr.gid) * g_value_bytes) + "))");
    c.line("(copy " + vsize() + " " + c.reg(reg) + " " + p + ")");
    return true;
  }
  return false;
}

// SLOW_RARE: the slow path of an operator whose inline way was written from `from` of the body on is rarely run. The
// statement starts a block of its own, which the code generator takes for cold: it is placed behind the function's other
// blocks, and a store to a register of the frame that only its call reads is made there (FRAME_DEAD). Only behind a test
// (an inline way always ends in a jump past the call, so the call is one arm of a test then): a call that every way
// runs would make the code before it cold as well. == and != are left as they are: Strings, Symbols and nil are
// compared as often as Integers, and their call is no rare way. The statement changes no value and no order of the
// program's effects.
void slow_rare(Ctx &c, int op, std::size_t from) {
  if (!g_slow_rare || !word_layout() || op == kOpEq || op == kOpNeq) return;
  if (c.body.text().find("(if ", from) == std::string::npos) return;
  c.line("(unlikely)");
}

// The slow path: the runtime does the whole operation.
void call_binop(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs) {
  // (Float upvars: a GETUPVAR's private box that the runtime's operator may hand to program code, a coerce)
  if (!c.pvf_held.empty()) c.line("(eval (call void &\"mrbbc_pvf_expose\" " + c.pvf_held + "))");
  if (c.op_send != 0 && opsend_call(c, op, dst, lhs, rhs)) return;  // (an operator method: opsend_call)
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
    cmp_give(c, r, dst, cmp, done);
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
// The header of a heap object (mrbrt.c's GCHdr) sits just before the object: its kind byte is kKindBeforeObject bytes before
// the object and its flag byte kFlagsBeforeObject. mrbrt.c checks both (the offsetof assertions beside GCHdr), so a header
// change moves them here and there together.
constexpr int kKindBeforeObject = 4;
constexpr int kFlagsBeforeObject = 3;
bool flt_inline() { return !g_no_flt_inline && word_layout() && g_value_bytes == g_pointer_bytes; }

// FLONUM: the word of the Float d, or 0 when it is an object (mrbrt_internal.h's flonum_word)
std::uint64_t flonum_word_of(double d) {
  std::uint64_t b;
  std::memcpy(&b, &d, sizeof b);
  const std::uint64_t t = b - 0x3800000000000000ULL;
  if (t & 0x7000000000000000ULL) return 0;
  return (t << 4) | (t >> 60) | 6;
}
// FLONUM: statements that set the double register x to the Float of the flonum word w (mrbrt.h): the word rotated right
// by four plus MRBBC_FLONUM_ADD.
std::string flonum_decode_text(Ctx &c, const std::string &w, const std::string &x) {
  // (unsigned: a logical shift, which tools/pathb-cg makes one rotate with the shift left)
  const std::string u = c.fresh(), lo = c.fresh(), hi = c.fresh(), r = c.fresh(), sr = c.fresh(), b = c.fresh(), d = c.fresh();
  const std::string ul = "unsigned_long", k = "(const " + ul + " ";
  return "(let " + u + " " + ul + " (bitcast " + ul + " " + w + ")) (let " + lo + " " + ul + " (cshr " + ul + " " + u + " " + k +
         "4))) (let " + hi + " " + ul + " (wshl " + ul + " " + u + " " + k + "60))) (let " + r + " " + ul + " (or " + ul + " " + lo +
         " " + hi + ")) (let " + sr + " " + wty() + " (bitcast " + wty() + " " + r + ")) (let " + b + " " + wty() + " (wadd " + wty() + " " +
         sr + " " + wconst(static_cast<long long>(0xd800000000000000ULL)) + ")) (let " + d + " double (bitcast double " + b +
         ")) (set " + x + " " + d + ")";
}
// Statements that set the double register x to the double of the word w, which is a Float's (a flonum or a box).
std::string known_flt_text(Ctx &c, const std::string &w, const std::string &x) {
  const std::string p = c.fresh(), dp = c.fresh(), d = c.fresh();
  std::string box = "(let " + p + " (ptr unsigned_char) (i2p (ptr unsigned_char) " + w + ")) (let " + dp + " (ptr double) (offset " +
                    p + " 0)) (let " + d + " double (load double " + dp + ")) (set " + x + " " + d + ")";
  if (!g_flonum) return box;
  const std::string m = c.fresh(), fl = c.fresh();
  return "(let " + m + " " + wty() + " (and " + wty() + " " + w + " " + wconst(7) + ")) (let " + fl + " bool (eq " + wty() + " " +
         m + " " + wconst(6) + ")) (if " + fl + " (then " + flonum_decode_text(c, w, x) + ") (else " + box + "))";
}

// A bool register: the word w (loaded from addr) is a Float. `x`, when the word is one, is set to its double.
std::string word_flt(Ctx &c, const std::string &addr, const std::string &w, const std::string &x) {
  const std::string wt = wty();
  std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), ok = c.fresh();
  c.line("(let " + ok + " bool (const bool 0))");
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  if (g_flonum) {
    const std::string fl = c.fresh();
    c.line("(let " + fl + " bool (eq " + wt + " " + m + " " + wconst(6) + "))");
    c.line("(if " + fl + " (then " + flonum_decode_text(c, w, x) + " (set " + ok + " " + fl + ")) (else");
  }
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  std::string pp = c.fresh(), p = c.fresh(), kp = c.fresh(), k = c.fresh(), is = c.fresh(), dp = c.fresh(), d = c.fresh();
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 0))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(kGcFlt) + ")))");
  c.line("(if " + is + " (then");
  c.line("(let " + dp + " (ptr double) (offset " + p + " 0))");
  c.line("(let " + d + " double (load double " + dp + "))");
  c.line("(set " + x + " " + d + ") (set " + ok + " " + is + ")))))))");
  if (g_flonum) c.line("))");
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

// The double of the Float whose word is in addr (a type fact proved it one: no test of the kind).
std::string flt_load(Ctx &c, const std::string &addr) {
  if (g_flonum) {
    const std::string w = load_word(c, addr), x = c.fresh();
    c.line("(let " + x + " double (i2f double (const long 0)))");
    c.line(known_flt_text(c, w, x));
    return x;
  }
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
  const bool f_left = ty_can_flt(A), i_left = !is_imm && !(c.ints_done && B == kTySmall) && ty_can_int(A) && ty_can_flt(B);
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

// NUM_SHORT: the short ways of numeric builtins in the lowered code, for the 8-byte word layout without counts. Each is the
// runtime builtin's own answer for the receivers it tests for, and any other receiver takes the call that follows.
// --no-num-short turns them off.
bool num_short() { return g_num_short && word_layout() && g_value_bytes == 8 && g_pointer_bytes == 8 && !g_rc_counts && !g_compact; }

// to_i of the value at r, in place, where the send is the builtin's for every receiver (lower_send's `zero`): a small Integer
// is its own answer, and a Float well inside the small Integers (a NaN fails both tests) is truncated here, as mrbbc_send0
// does (cf2i's trap cannot fire). Anything else falls to the code after, the runtime's call.
void emit_to_i_short(Ctx &c, const std::string &r, const std::string &done) {
  const std::string wt = wty(), w = load_word(c, r), is = word_is_int(c, w);
  c.line("(if " + is + " (then (goto " + done + ")))");
  const std::string lo = c.fresh(), hi = c.fresh(), a = c.fresh(), b = c.fresh(), v = c.fresh(), sw = c.fresh(),
                    t = c.fresh(), q = c.fresh(), d = c.fresh();
  c.line("(let " + d + " double (i2f double (const long 0)))");
  const std::string isf = word_flt(c, r, w, d);
  c.line("(if " + isf + " (then");
  c.line("(let " + lo + " double (i2f double (const long -4000000000000000000)))");
  c.line("(let " + hi + " double (i2f double (const long 4000000000000000000)))");
  c.line("(let " + a + " bool (lt.f double " + lo + " " + d + "))");
  c.line("(let " + b + " bool (lt.f double " + d + " " + hi + "))");
  c.line("(if " + a + " (then (if " + b + " (then");
  c.line("(let " + v + " long (cf2i long " + d + "))");
  c.line("(let " + sw + " long (wshl long " + v + " (const long 1)))");
  c.line("(let " + t + " long (or long " + sw + " (const long 1)))");
  c.line("(let " + q + " (ptr long) (offset " + r + " 0))");
  c.line("(store long " + q + " " + t + ")");
  c.line("(goto " + done + ")))))");
  c.line("))");
}

// NUM_SHORT: `[R[src], R[src+1]].min` (max: .max) of two small Integers into R[dst], on the words (which order as the
// Integers do): the second only when it is strictly the smaller (max: the greater), as mrbbc_vals_minmax picks. Other
// items fall to the code after, that call.
void emit_minmax_short(Ctx &c, const std::string &dst, const std::string &a, const std::string &b, bool max, const std::string &done) {
  const std::string wt = wty(), wa = load_word(c, a), wb = load_word(c, b), both = c.fresh(), bit = c.fresh(), is = c.fresh(),
                    second = c.fresh(), p = c.fresh();
  c.line("(let " + both + " " + wt + " (and " + wt + " " + wa + " " + wb + "))");
  c.line("(let " + bit + " " + wt + " (and " + wt + " " + both + " " + wconst(1) + "))");
  c.line("(let " + is + " bool (eq " + wt + " " + bit + " " + wconst(1) + "))");
  c.line("(if " + is + " (then");
  c.line("(let " + second + " bool (lt.s " + wt + " " + (max ? wa + " " + wb : wb + " " + wa) + "))");
  c.line("(let " + p + " (ptr " + wt + ") (offset " + dst + " 0))");
  c.line("(if " + second + " (then (store " + wt + " " + p + " " + wb + ")) (else (store " + wt + " " + p + " " + wa + ")))");
  c.line("(goto " + done + ")))");
}

// NUM_SHORT: R[a] = R[a].clamp(R[a+1], R[a+2]) of three small Integers with the low bound not above the high one, on the
// words, as core_clamp answers them. Anything else falls to the code after, the runtime's call.
void emit_clamp_short(Ctx &c, const std::string &r, const std::string &lo, const std::string &hi, const std::string &done) {
  const std::string wt = wty(), w = load_word(c, r), wl = load_word(c, lo), wh = load_word(c, hi), m1 = c.fresh(), m2 = c.fresh(),
                    bit = c.fresh(), is = c.fresh(), ord = c.fresh(), below = c.fresh(), above = c.fresh(), p = c.fresh();
  c.line("(let " + m1 + " " + wt + " (and " + wt + " " + w + " " + wl + "))");
  c.line("(let " + m2 + " " + wt + " (and " + wt + " " + m1 + " " + wh + "))");
  c.line("(let " + bit + " " + wt + " (and " + wt + " " + m2 + " " + wconst(1) + "))");
  c.line("(let " + is + " bool (eq " + wt + " " + bit + " " + wconst(1) + "))");
  c.line("(if " + is + " (then");
  c.line("(let " + ord + " bool (le.s " + wt + " " + wl + " " + wh + "))");
  c.line("(if " + ord + " (then");
  c.line("(let " + below + " bool (lt.s " + wt + " " + w + " " + wl + "))");
  c.line("(let " + above + " bool (lt.s " + wt + " " + wh + " " + w + "))");
  c.line("(let " + p + " (ptr " + wt + ") (offset " + r + " 0))");
  c.line("(if " + below + " (then (store " + wt + " " + p + " " + wl + ")) (else (if " + above + " (then (store " + wt + " " + p + " " + wh + ")))))");
  c.line("(goto " + done + ")))))");
}

// Arrays in the lowered code: Array#[] and Array#[]= of an Integer index (GETIDX, GETIDX0, SETIDX) and Array#size and
// length run inline when the receiver is an Array (emit_ary_get, emit_ary_set, emit_ary_size), as the runtime's own fast
// paths in mrbbc_getidx, mrbbc_setidx and mrbbc_send0 do; anything else falls through to the caller's runtime call. An
// Array is an MAry (mrbrt_internal.h: long len, cap; MV *items) behind a GCHdr whose kind byte, 4 bytes before the object,
// is GC_ARY, and whose next byte holds the frozen bit (bit 1); mrbrt.c checks both. The word layouts read the object
// where a word is a pointer (as for the Floats, flt_inline). The 16-byte layout reads the tag byte and the address at
// offset 8 on an LP64 target, where the C long of the length is as wide as the int64 of the index.
constexpr int kGcStr = 1, kGcAry = 2;
constexpr int kTagStr = 4, kTagAry = 5, kTagSym = 6, kTagHash = 10;
bool ary_index_inline() { return word_layout() ? g_value_bytes == g_pointer_bytes : g_pointer_bytes == 8; }
// Whether a site indexes an Array inline. The runtime's GETIDX and SETIDX take it before any program or native method of
// the name but one of a subclass of Array (ary_index_core), so another definition changes nothing; the size builds leave the code out of a program that has one.
bool ary_index_plain(const Shared &sh, const std::string &name) {
  return ary_index_inline() && (!g_shared_dispatch || (sh.defined.count(name) == 0 && sh.native_names.count(name) == 0));
}
// the IR type of an index and of an Array's length
std::string ary_ity() { return word_layout() ? wty() : i64ty(); }

// Opens `if` blocks that run when the value at addr is an object of the GC kind (its tag in the 16-byte layout), or of that
// kind or the next one (two), adding
// their count to `opened` (the caller closes each with "))"), and gives the object's address, a (ptr unsigned_char) register.
std::string open_if_kind(Ctx &c, const std::string &addr, int kind, int tag, int &opened, bool two = false) {
  // whether the byte b is v, or v or v + 1
  auto byte_is = [&](const std::string &b, int v, const std::string &is) {
    if (!two) return c.line("(let " + is + " bool (eq unsigned_char " + b + " (const unsigned_char " + num(v) + ")))");
    const std::string it = ary_ity(), n = c.fresh(), d = c.fresh();
    c.line("(let " + n + " " + it + " (iconv " + it + " " + b + "))");
    c.line("(let " + d + " " + it + " (wsub " + it + " " + n + " (const " + it + " " + num(v) + ")))");
    c.line("(let " + is + " bool (lt.u " + it + " " + d + " (const " + it + " 2)))");
  };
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
    c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kKindBeforeObject) + "))");
    c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
    byte_is(k, kind, is);
    c.line("(if " + is + " (then");
    opened += 3;
    return p;
  }
  const std::string t = load_tag(c, addr);
  std::string is = two ? c.fresh() : tag_is(c, t, tag);
  if (two) byte_is(t, tag, is);
  c.line("(if " + is + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + addr + " 8))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  opened += 1;
  return p;
}

std::string open_if_ary(Ctx &c, const std::string &addr, int &opened) { return open_if_kind(c, addr, kGcAry, kTagAry, opened); }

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
                            std::string *off_out = nullptr, const std::string &bytes = vsize()) {
  const std::string it = ary_ity();
  std::string lp = c.fresh(), len = c.fresh(), j = i, in = c.fresh();
  c.line("(let " + lp + " (ptr " + it + ") (offset " + p + " 0))");
  c.line("(let " + len + " " + it + " (load " + it + " " + lp + "))");
  // 0 <= j < len in one unsigned comparison
  if (idx_const) {
    c.line("(let " + in + " bool (lt.u " + it + " " + j + " " + len + "))");
  } else {
    // An index in 0...len takes that one test (a negative i is a huge unsigned number, so it fails it); only then is
    // i + len taken and tested, as fe_inline_code's index_in does.
    j = c.fresh();
    const std::string back = c.fresh(), within = c.fresh();
    c.line("(let " + j + " " + it + " " + i + ")");
    c.line("(let " + within + " bool (lt.u " + it + " " + j + " " + len + "))");
    c.line("(if " + within + " (then) (else (unlikely)");
    c.line("(let " + back + " " + it + " (wadd " + it + " " + i + " " + len + "))");
    c.line("(set " + j + " " + back + ")))");
    c.line("(let " + in + " bool (lt.u " + it + " " + j + " " + len + "))");
  }
  c.line("(if " + in + " (then");
  opened += 1;
  std::string ipp = c.fresh(), items = c.fresh(), off = c.fresh(), e = c.fresh();
  c.line("(let " + ipp + " (ptr (ptr unsigned_char)) (offset " + p + " " + num(2 * g_pointer_bytes) + "))");
  c.line("(let " + items + " (ptr unsigned_char) (load (ptr unsigned_char) " + ipp + "))");
  c.line("(let " + off + " " + it + " (wmul " + it + " " + j + " (const " + it + " " + bytes + ")))");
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
void ary_index_core(Ctx &c, const Shared &sh, const std::string &name, const std::string &p, int &opened);
void emit_ary_get(Ctx &c, const Shared &sh, const std::string &dst, const std::string &recv, const std::string &idx, long long idx_const,
                  const std::string &done, const Unboxed *give = nullptr, bool fitems = false) {
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  ary_index_core(c, sh, "[]", p, opened);
  const std::string i = idx.empty() ? "(const " + ary_ity() + " " + num(idx_const) + ")" : open_if_index(c, idx, opened);
  std::string off;
  const std::string e = open_if_element(c, p, i, idx.empty(), opened, &off);
  if (fitems && flt_inline()) emit_ary_fitem(c, p, e, off, give, done);  // (Float items of Arrays)
  c.line("(copy " + vsize() + " " + dst + " " + e + ")");
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// Opens an `if` block that runs when the Array at p is not of a program subclass that has the name (mrbrt.c's MULTI_SUBCLASS,
// bits 2 and 3 of the flags). No test where the program has no such class or no method of the name.
void ary_index_core(Ctx &c, const Shared &sh, const std::string &name, const std::string &p, int &opened) {
  // (sdef_consts: an Array constant with singleton methods has a class of its own too, mrbbc_ary_own)
  if (g_ary_sub_unknown || !sh.sdef_consts.empty()
          ? sh.defined.count(name) == 0 && sh.native_names.count(name) == 0 && !sh.dyn_names
          : g_ary_sub_names.count(name) == 0)
    return;
  std::string fp = c.fresh(), f = c.fresh(), m = c.fresh(), core = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kFlagsBeforeObject) + "))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + m + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 12)))");
  c.line("(let " + core + " bool (ne unsigned_char " + m + " (const unsigned_char 12)))");
  c.line("(if " + core + " (then");
  ++opened;
}

// recv[idx] = val when recv is an Array that is not frozen and idx an Integer in range, then a jump to `done` (an index
// past the end grows the Array, and a frozen one raises FrozenError: both on the slow path).
void emit_ary_set(Ctx &c, const Shared &sh, const std::string &recv, const std::string &idx, const std::string &val, const std::string &done) {
  int opened = 0;
  const std::string p = open_if_ary(c, recv, opened);
  ary_index_core(c, sh, "[]=", p, opened);
  std::string fp = c.fresh(), f = c.fresh(), fm = c.fresh(), thawed = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kFlagsBeforeObject) + "))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 2)))");
  c.line("(let " + thawed + " bool (eq unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + thawed + " (then");
  ++opened;
  const std::string i = open_if_index(c, idx, opened);
  const std::string e = open_if_element(c, p, i, false, opened);
  if (g_rc_heap && word_layout()) {
    // (the item is a counted holder: the new word counts, the old one is released)
    const std::string w = load_word(c, val);
    c.line("(eval (call void &\"mrbbc_rc_inc_word\" " + w + ")) (eval (call void &\"mrbbc_rc_store_word\" " + e + " " + w + "))");
  } else {
    c.line("(copy " + vsize() + " " + e + " " + val + ")");
  }
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// dst = recv.getbyte(idx) when recv is a String and idx an Integer in range, then a jump to `done`. An MStr has its length
// and the address of its bytes where an MAry has its length and its items' (mrbrt.c checks it).
void emit_str_getbyte(Ctx &c, const std::string &dst, const std::string &recv, const std::string &idx, const std::string &done) {
  int opened = 0;
  const std::string p = open_if_kind(c, recv, kGcStr, kTagStr, opened);
  const std::string i = open_if_index(c, idx, opened);
  const std::string e = open_if_element(c, p, i, false, opened, nullptr, "1"), it = ary_ity(), b = c.fresh(), v = c.fresh();
  c.line("(let " + b + " unsigned_char (load unsigned_char " + e + "))");
  c.line("(let " + v + " " + it + " (iconv " + it + " " + b + "))");
  if (word_layout()) store_small(c, dst, v);
  else store_int(c, dst, v);
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// dst = recv.setbyte(idx, val) when recv is a String that owns its bytes and is neither frozen nor static, idx an Integer in
// range and val an Integer of the inline range, then a jump to `done`. What mrbbc_str_setbyte does through check_mutable: the
// cached answer about the bytes (MStr.ascii_len) goes. The other cases, and every error, are the call's.
void emit_str_setbyte(Ctx &c, const std::string &dst, const std::string &recv, const std::string &idx, const std::string &val,
                      const std::string &done) {
  int opened = 0;
  const std::string it = ary_ity(), p = open_if_kind(c, recv, kGcStr, kTagStr, opened);
  const std::string fp = c.fresh(), f = c.fresh(), fm = c.fresh(), thawed = c.fresh();
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kFlagsBeforeObject) + "))");
  c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
  c.line("(let " + fm + " unsigned_char (and unsigned_char " + f + " (const unsigned_char 34)))");  // (frozen, stack)
  c.line("(let " + thawed + " bool (eq unsigned_char " + fm + " (const unsigned_char 0)))");
  c.line("(if " + thawed + " (then");
  ++opened;
  // (a borrowed String, whose first write copies it, has no capacity)
  const std::string cp = c.fresh(), cap = c.fresh(), owned = c.fresh();
  c.line("(let " + cp + " (ptr " + it + ") (offset " + p + " " + num(g_pointer_bytes) + "))");
  c.line("(let " + cap + " " + it + " (load " + it + " " + cp + "))");
  c.line("(let " + owned + " bool (ne " + it + " " + cap + " (const " + it + " 0)))");
  c.line("(if " + owned + " (then");
  ++opened;
  const std::string v = open_if_index(c, val, opened);
  const std::string i = open_if_index(c, idx, opened);
  const std::string e = open_if_element(c, p, i, false, opened, nullptr, "1"), b = c.fresh(), r = c.fresh(), ap = c.fresh();
  c.line("(let " + r + " " + it + " (and " + it + " " + v + " (const " + it + " 255)))");
  c.line("(let " + b + " unsigned_char (iconv unsigned_char " + r + "))");
  c.line("(let " + ap + " (ptr " + it + ") (offset " + p + " " + num(4 * g_pointer_bytes) + "))");
  c.line("(store " + it + " " + ap + " (const " + it + " 0))");
  c.line("(store unsigned_char " + e + " " + b + ")");
  if (word_layout()) store_small(c, dst, r);
  else store_int(c, dst, r);
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// WORD_LOAD: dst = recv.byteslice(at, n).unpack1(format) for a little-endian Integer of `size` bytes (sign: a signed one), then
// `jump`, when recv is a String of no program class, at and n are Integers of the inline range, n is the size and the place is
// wholly inside (at >= 0). A word of 4 or 8 bytes is one load, which the backends make without an alignment (the C backend's
// is a memcpy), on a little-endian target; `--big-endian` reads the bytes one by one, as the 2 of a short one always are. An
// Integer that the layout does not hold inline (a 64-bit one past the small range, an unsigned one past 2^63) is the calls'
// to make, as every other case and every error is.
// WORD_LOADS: the same for the words of `recv.byteslice(at, n).unpack(format)`, one after the other from `at`, each into its
// own register: words[k] is a word's size in bytes, plus 0x100 for a signed one, and n is their sum. Every test comes before
// the first store (a register of dsts may be the one that `at` was read from), and `before` between the tests and the stores.
void emit_str_words(Ctx &c, const std::vector<std::string> &dsts, const std::string &recv, const std::string &at,
                    const std::string &n, const std::vector<int> &words, const std::string &before, const std::string &jump) {
  int opened = 0, total = 0;
  for (int word : words) total += word & 0xff;
  const std::string it = ary_ity(), p = open_if_kind(c, recv, kGcStr, kTagStr, opened);
  auto k = [&](long long v) { return "(const " + it + " " + num(v) + ")"; };
  auto test = [&](const std::string &cond) {
    const std::string b = c.fresh();
    c.line("(let " + b + " bool " + cond + ")");
    c.line("(if " + b + " (then");
    ++opened;
  };
  // (MStr's sub is the second byte after len, cap and p, as emit_chr_at reads it: 1 for an instance of a subclass, which may
  // have a byteslice of its own)
  const std::string sp = c.fresh(), sub = c.fresh();
  c.line("(let " + sp + " (ptr unsigned_char) (offset " + p + " " + num(3 * g_pointer_bytes + 1) + "))");
  c.line("(let " + sub + " unsigned_char (load unsigned_char " + sp + "))");
  test("(eq unsigned_char " + sub + " (const unsigned_char 0))");
  const std::string count = open_if_index(c, n, opened);
  test("(eq " + it + " " + count + " " + k(total) + ")");
  const std::string i = open_if_index(c, at, opened);
  // 0 <= at <= len - total
  const std::string lp = c.fresh(), len = c.fresh(), room = c.fresh();
  c.line("(let " + lp + " (ptr " + it + ") (offset " + p + " 0))");
  c.line("(let " + len + " " + it + " (load " + it + " " + lp + "))");
  c.line("(let " + room + " " + it + " (wsub " + it + " " + len + " " + k(total) + "))");
  test("(le.s " + it + " " + k(0) + " " + room + ")");
  test("(le.u " + it + " " + i + " " + room + ")");
  const std::string bpp = c.fresh(), bytes = c.fresh(), e0 = c.fresh();
  c.line("(let " + bpp + " (ptr (ptr unsigned_char)) (offset " + p + " " + num(2 * g_pointer_bytes) + "))");
  c.line("(let " + bytes + " (ptr unsigned_char) (load (ptr unsigned_char) " + bpp + "))");
  c.line("(let " + e0 + " (ptr unsigned_char) (offset " + bytes + " " + i + "))");
  std::vector<std::string> values;
  int from = 0;
  for (int word : words) {
    const int size = word & 0xff;
    const bool sign = (word & 0x100) != 0;
    std::string e = e0;
    if (from != 0) {
      e = c.fresh();
      c.line("(let " + e + " (ptr unsigned_char) (offset " + e0 + " " + num(from) + "))");
    }
    from += size;
    std::string v;
    const bool whole = size > 2 && !g_big_endian;
    if (whole) {
      const std::string wt = size == 8 ? it : "int", wp = c.fresh(), w = c.fresh();
      c.line("(let " + wp + " (ptr " + wt + ") (offset " + e + " 0))");
      c.line("(let " + w + " " + wt + " (load " + wt + " " + wp + "))");
      v = w;
      if (size == 4) {  // (widened with its sign, which goes: the unsigned word, as the bytes give it)
        const std::string wide = c.fresh(), low = c.fresh();
        c.line("(let " + wide + " " + it + " (iconv " + it + " " + w + "))");
        c.line("(let " + low + " " + it + " (and " + it + " " + wide + " " + k(0xffffffffLL) + "))");
        v = low;
      }
    }
    for (int b = 0; !whole && b < size; ++b) {
      const std::string bp = c.fresh(), byte = c.fresh(), w = c.fresh();
      c.line("(let " + bp + " (ptr unsigned_char) (offset " + e + " " + num(b) + "))");
      c.line("(let " + byte + " unsigned_char (load unsigned_char " + bp + "))");
      c.line("(let " + w + " " + it + " (iconv " + it + " " + byte + "))");
      if (b == 0) {
        v = w;
        continue;
      }
      const std::string sh = c.fresh(), acc = c.fresh();
      c.line("(let " + sh + " " + it + " (wshl " + it + " " + w + " " + k(8 * b) + "))");
      c.line("(let " + acc + " " + it + " (or " + it + " " + v + " " + sh + "))");
      v = acc;
    }
    if (size == 8) {
      if (!sign) test("(le.s " + it + " " + k(0) + " " + v + ")");
      if (word_layout()) {
        const std::string up = c.fresh();
        c.line("(let " + up + " " + it + " (wadd " + it + " " + v + " " + k(small_max() + 1) + "))");
        test("(le.u " + it + " " + up + " " + k(2 * small_max() + 1) + ")");
      }
    } else if (sign) {
      // (the sign bit's weight taken twice off: x ^ m - m)
      const std::string x = c.fresh(), r = c.fresh();
      c.line("(let " + x + " " + it + " (xor " + it + " " + v + " " + k(1LL << (8 * size - 1)) + "))");
      c.line("(let " + r + " " + it + " (wsub " + it + " " + x + " " + k(1LL << (8 * size - 1)) + "))");
      v = r;
    }
    values.push_back(v);
  }
  if (const std::size_t end = before.find_last_not_of(" \n"); end != std::string::npos) c.line(before.substr(0, end + 1));
  for (std::size_t w = 0; w < words.size(); ++w) {
    if (word_layout()) store_small(c, dsts[w], values[w]);
    else store_int(c, dsts[w], values[w]);
  }
  c.line(jump);
  close_ifs(c, opened);
}
void emit_str_word(Ctx &c, const std::string &dst, const std::string &recv, const std::string &at, const std::string &n, int size,
                   bool sign, const std::string &jump) {
  std::vector<std::string> dsts(1, dst);
  std::vector<int> words(1, size | (sign ? 0x100 : 0));
  emit_str_words(c, dsts, recv, at, n, words, std::string(), jump);
}

// The int register of mrbbc_chr_at(recv, idx) (idx empty: 0), or with enc of mrbbc_chr_enc_at: the byte of a String of no
// program class at an Integer in range, or -1. The in-place tests decide as the runtime's do, so there is no call; a program
// that is lowered for size (--compact) keeps the call.
std::string emit_chr_at(Ctx &c, const std::string &recv, const std::string &idx, bool enc) {
  const std::string got = c.fresh();
  if (g_compact || g_utf8_strings || !ary_index_inline()) {
    c.line("(let " + got + " int (call int &\"" + (enc ? "mrbbc_chr_enc_at" : "mrbbc_chr_at") + (idx.empty() ? "0" : "") + "\" " + recv + "))");
    return got;
  }
  c.line("(let " + got + " int (const int -1))");
  int opened = 0;
  const std::string p = open_if_kind(c, recv, kGcStr, kTagStr, opened);
  auto field = [&](int at) {  // (MStr's enc and sub are the bytes after len, cap and p: mrbrt.c checks it)
    const std::string fp = c.fresh(), f = c.fresh();
    c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " " + num(3 * g_pointer_bytes + at) + "))");
    c.line("(let " + f + " unsigned_char (load unsigned_char " + fp + "))");
    return f;
  };
  const std::string core = c.fresh();
  c.line("(let " + core + " bool (eq unsigned_char " + field(1) + " (const unsigned_char 0)))");
  c.line("(if " + core + " (then");
  ++opened;
  const std::string i = idx.empty() ? "(const " + ary_ity() + " 0)" : open_if_index(c, idx, opened);
  const std::string e = open_if_element(c, p, i, idx.empty(), opened, nullptr, "1"), b = c.fresh(), v = c.fresh();
  c.line("(let " + b + " unsigned_char (load unsigned_char " + e + "))");
  c.line("(let " + v + " int (iconv int " + b + "))");
  if (enc) {
    const std::string n = c.fresh(), hi = c.fresh(), all = c.fresh();
    c.line("(let " + n + " int (iconv int " + field(0) + "))");
    c.line("(let " + hi + " int (wmul int " + n + " (const int 256)))");
    c.line("(let " + all + " int (or int " + v + " " + hi + "))");
    c.line("(set " + got + " " + all + ")");
  } else {
    c.line("(set " + got + " " + v + ")");
  }
  close_ifs(c, opened);
  return got;
}

// dst = recv.size (or length) when recv is an Array or a String (kinds 1 and 2, whose objects start with the length; a
// String's size is its bytes', as mrbbc_send0 gives it), or recv.bytesize when it is a String (str), then a jump to `done`.
void emit_ary_size(Ctx &c, const std::string &dst, const std::string &recv, const std::string &done, bool str = false) {
  int opened = 0;
  const bool array = !str && g_utf8_strings;  // (a String's size is the runtime's)
  const std::string p = open_if_kind(c, recv, array ? kGcAry : kGcStr, array ? kTagAry : kTagStr, opened, !str && !array);
  const std::string it = ary_ity();
  std::string lp = c.fresh(), len = c.fresh();
  c.line("(let " + lp + " (ptr " + it + ") (offset " + p + " 0))");
  c.line("(let " + len + " " + it + " (load " + it + " " + lp + "))");
  if (word_layout()) store_small(c, dst, len);  // a length is in the small range
  else store_int(c, dst, len);
  c.line("(goto " + done + ")");
  close_ifs(c, opened);
}

// ISA_INLINE: the answer of a class test (class_test) at R[a], x.is_a?(C) or C === x, to R[a], then a jump to `done`, when x
// is a value that the kind byte or the word decides. An Array, a String or a Hash (an instance of a program subclass has the kind
// too) is of a core C when its kind is C's, a small Integer is of Integer alone and a Symbol of Symbol alone (the s-expression
// code's `x.is_a?(Integer)` of a Symbol or an Integer, which was a call for every Symbol). Any other value falls through to the
// caller's runtime call (an instance may be a BasicObject, which has no is_a?).
constexpr int kGcClo = 10;
constexpr int kGcObjKind = 5;  // (GC_OBJ: a program object)
// (x is R[a] and C R[a+1] for is_a?, the other way round for ===. objects: every instance of a program class has is_a? (no
// class sits under BasicObject alone); the === is the class's, which any object can be asked. Such an instance is of no core C.)
// Of a class of the program that no core value is of (kClassApart), an instance of exactly that class is of it, and any other
// instance goes to the call, which walks its superclasses.
void emit_class_test(Ctx &c, const ClassTest &t, unsigned a, const std::string &done, bool objects) {
  const std::string dst = c.reg(a), r = c.reg(t.eqq ? a + 1 : a);
  if (t.eqq) objects = true;
  const std::string wt = wty(), w = load_word(c, r);
  std::string m = c.fresh(), al = c.fresh(), nz = c.fresh(), pp = c.fresh(), p = c.fresh(), kp = c.fresh(), k = c.fresh();
  c.line("(let " + m + " " + wt + " (and " + wt + " " + w + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + wt + " " + m + " " + wconst(0) + "))");
  c.line("(let " + nz + " bool (ne " + wt + " " + w + " " + wconst(0) + "))");
  c.line("(if " + al + " (then (if " + nz + " (then");
  c.line("(let " + pp + " (ptr (ptr unsigned_char)) (offset " + r + " 0))");
  c.line("(let " + p + " (ptr unsigned_char) (load (ptr unsigned_char) " + pp + "))");
  c.line("(let " + kp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + k + " unsigned_char (load unsigned_char " + kp + "))");
  for (int other : {kGcStr, kGcAry, kGcHash, kGcObjKind}) {
    if (other == kGcObjKind && !objects) continue;
    const std::string is = c.fresh();
    c.line("(let " + is + " bool (eq unsigned_char " + k + " (const unsigned_char " + num(other) + ")))");
    c.line("(if " + is + " (then");
    if (t.kind == kClassApart && other == kGcObjKind) {
      const std::string op = c.fresh(), have = c.fresh(), same = c.fresh(), want = load_word(c, c.reg(t.eqq ? a : a + 1));
      c.line("(let " + op + " (ptr " + wt + ") (offset " + p + " 0))");  // (MObj.cls)
      c.line("(let " + have + " " + wt + " (load " + wt + " " + op + "))");
      c.line("(let " + same + " bool (eq " + wt + " " + have + " " + want + "))");
      c.line("(if " + same + " (then");
      store_tag(c, dst, kTagTrue);
      c.line("(goto " + done + ")");
      c.line("))))");
      continue;
    }
    store_tag(c, dst, other == t.kind ? kTagTrue : kTagFalse);
    c.line("(goto " + done + ")");
    c.line("))");
  }
  c.line("))))");
  const std::string small = word_is_int(c, w);
  c.line("(if " + small + " (then");
  store_tag(c, dst, t.kind == kGcSmallInt ? kTagTrue : kTagFalse);
  c.line("(goto " + done + ")");
  c.line("))");
  // a Symbol's word, (index << 2) | 2 (FLONUM: (index << 3) | 2, and a flonum goes on): of Symbol alone (the class has no instance of another form and no subclass's)
  const std::string sm = c.fresh(), sym = c.fresh();
  c.line("(let " + sm + " " + wt + " (and " + wt + " " + w + " " + wconst(sym_mask()) + "))");
  c.line("(let " + sym + " bool (eq " + wt + " " + sm + " " + wconst(2) + "))");
  c.line("(if " + sym + " (then");
  store_tag(c, dst, t.kind == kGcSym ? kTagTrue : kTagFalse);
  c.line("(goto " + done + ")");
  c.line("))");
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
  c.line("(let " + fp + " (ptr unsigned_char) (offset " + p + " -" + std::to_string(kFlagsBeforeObject) + "))");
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
  if (g_rc_heap) c.line("(eval (call void &\"mrbbc_rc_store_word\" " + ep + " " + wconst(8) + "))");  // (the old item released)
  else c.line("(store " + wt + " " + ep + " " + wconst(8) + ")");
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

// The steps of the unboxed Float return (mrbbc_fret_ask, _take, _give and _got) as IR: RT_DIRECT stores and loads the
// runtime's state by name (mrbbc_rt_fret_*), else the calls.
// (the address is the data name itself, an operand of the load or store: a register made of it QBE would compute once at
// the function's entry and keep in a register throughout)
std::string rt_sym(const char *name) { return std::string("@\"") + name + "\""; }
// The alias owner a lookup left is dropped before a call that binds no method by a lookup: the store by name, or the
// runtime's call (--no-rt-direct, the form of a runtime whose state is a thread's own).
std::string alias_owner_clear_ir() {
  return g_rt_direct ? "(store long @\"mrbbc_rt_alias_owner\" (const long 0))" : "(eval (call void &\"mrbbc_alias_owner_clear\"))";
}
std::string fret_ask_ir() {
  if (!g_rt_direct) return "(eval (call void &\"mrbbc_fret_ask\"))";
  const std::string rq = rt_sym("mrbbc_rt_fret_req"), gv = rt_sym("mrbbc_rt_fret_given");
  return "(store long " + rq + " (const long 1)) (store long " + gv + " (const long 0))";
}
std::string fret_give_ir(const std::string &d) {
  if (!g_rt_direct) return "(eval (call void &\"mrbbc_fret_give\" " + d + "))";
  const std::string dp = rt_sym("mrbbc_rt_fret_d"), gv = rt_sym("mrbbc_rt_fret_given");
  return "(store double " + dp + " " + d + ") (store long " + gv + " (const long 1))";
}

// Floats returned unboxed (flt_ret): a RETURN's operand u that a Float operator left in a double is given to the caller
// when it asked (fret, the request taken on entry), else boxed into its register reg, as the return then reads it.
void emit_fret_give(Ctx &c, const std::string &fret, const std::string &reg, const Unboxed &u) {
  const std::string asked = c.fresh();
  c.line("(let " + asked + " bool (ne long " + fret + " (const long 0)))");
  c.line("(if " + u.flag + " (then (if " + asked + " (then " + fret_give_ir(u.d) + ") (else (eval (call void &\"mrbbc_flt_box\" " +
         reg + " " + u.d + "))))))");
}

// after a call that asked for an unboxed Float (lower_irep's fret_site): the double and whether the callee gave one (else
// its register holds the value, as after any call)
Unboxed emit_fret_got(Ctx &c) {
  const Unboxed u{c.fresh(), c.fresh()};
  const std::string g = c.fresh();
  if (g_rt_direct) {
    const std::string gv = rt_sym("mrbbc_rt_fret_given"), dp = rt_sym("mrbbc_rt_fret_d");
    c.line("(let " + g + " long (load long " + gv + "))");
    c.line("(store long " + gv + " (const long 0))");
    c.line("(let " + u.flag + " bool (ne long " + g + " (const long 0)))");
    c.line("(let " + u.d + " double (load double " + dp + "))");
    return u;
  }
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
  // (a Float or a small integer that the type facts prove is read with no test)
  auto boxed = [&](unsigned r, const std::string &v, const std::string &ok) {
    const int ty = r == a ? c.ty_a : c.ty_b;
    if (ty == kTyFlt || (ty == kTySmall && word_layout())) {
      const std::string d = ty == kTyFlt ? flt_load(c, c.reg(r)) : int_to_double(c, load_word(c, c.reg(r)));
      c.line("(set " + v + " " + d + ") (set " + ok + " (const bool 1))");
      return;
    }
    flt_operand(c, c.reg(r), v, ok);
  };
  auto operand = [&](const Unboxed *u, unsigned r, const std::string &v, const std::string &ok) {
    if (u == nullptr) {
      boxed(r, v, ok);
      return;
    }
    c.line("(if " + u->flag + " (then (set " + v + " " + u->d + ") (set " + ok + " (const bool 1))) (else");
    boxed(r, v, ok);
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
  const std::size_t from = c.body.size();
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
    if (A != kTyFlt && B != kTyFlt && !(g_no_mul_inline && op == kOpMul) &&
        !c.ints_done && (int_inline_here(c) || (A == kTySmall && B == kTySmall)))
      always = emit_word_op(c, op, dst, lhs, rhs_reg, imm, done, cmp);
    if (!always) always = emit_flt_op(c, op, dst, lhs, is_imm ? std::string() : rhs_reg, imm, done, cmp);
    if (!always) slow_rare(c, op, from);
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

bool ary_operand_core(Shared &sh, const std::string &name);

// STR_EQ_INLINE: fast path for String#== and String#!= of two Strings in a word layout when closed-world analysis proves
// String#== (and String#!= for !=) is the core's own (ary_operand_core). For a plain String receiver (!MStr.sub):
// pointer equality (va == vb) is always true; length mismatch, first-byte mismatch or last-byte mismatch is always false;
// empty, 1-byte and 2-byte matches are always true. Longer strings whose first and last bytes match fall through to
// mrbbc_binop.
void emit_str_eq_fast(Ctx &c, int op, const std::string &dst, const std::string &lhs, const std::string &rhs,
                      std::string va, std::string vb, const std::string &done, const std::string &cmp) {
  const std::string w = wty();
  if (va.empty()) va = load_word(c, lhs);
  if (vb.empty()) vb = load_word(c, rhs);
  auto give_bool = [&](bool eq) {
    const bool res = op == kOpEq ? eq : !eq;
    store_tag(c, dst, res ? kTagTrue : kTagFalse);
    if (!cmp.empty()) c.line("(set " + cmp + " (const bool " + num(res ? 1 : 0) + "))");
    c.line("(goto " + done + ")");
  };
  const std::string orab = c.fresh(), m = c.fresh(), al = c.fresh(), nza = c.fresh();
  c.line("(let " + orab + " " + w + " (or " + w + " " + va + " " + vb + "))");
  c.line("(let " + m + " " + w + " (and " + w + " " + orab + " " + wconst(7) + "))");
  c.line("(let " + al + " bool (eq " + w + " " + m + " " + wconst(0) + "))");
  c.line("(if " + al + " (then");
  c.line("(let " + nza + " bool (ne " + w + " " + va + " " + wconst(0) + "))");
  c.line("(if " + nza + " (then");
  const std::string ppa = c.fresh(), pa = c.fresh(), kpa = c.fresh(), ka = c.fresh(), isa = c.fresh();
  c.line("(let " + ppa + " (ptr (ptr unsigned_char)) (offset " + lhs + " 0))");
  c.line("(let " + pa + " (ptr unsigned_char) (load (ptr unsigned_char) " + ppa + "))");
  c.line("(let " + kpa + " (ptr unsigned_char) (offset " + pa + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + ka + " unsigned_char (load unsigned_char " + kpa + "))");
  c.line("(let " + isa + " bool (eq unsigned_char " + ka + " (const unsigned_char " + num(kGcStr) + ")))");
  c.line("(if " + isa + " (then");
  const std::string spa = c.fresh(), suba = c.fresh(), plain = c.fresh();
  c.line("(let " + spa + " (ptr unsigned_char) (offset " + pa + " " + num(3 * g_pointer_bytes + 1) + "))");
  c.line("(let " + suba + " unsigned_char (load unsigned_char " + spa + "))");
  c.line("(let " + plain + " bool (eq unsigned_char " + suba + " (const unsigned_char 0)))");
  c.line("(if " + plain + " (then");
  const std::string same = c.fresh();
  c.line("(let " + same + " bool (eq " + w + " " + va + " " + vb + "))");
  c.line("(if " + same + " (then");
  give_bool(true);
  c.line("))");
  const std::string nzb = c.fresh();
  c.line("(let " + nzb + " bool (ne " + w + " " + vb + " " + wconst(0) + "))");
  c.line("(if " + nzb + " (then");
  const std::string ppb = c.fresh(), pb = c.fresh(), kpb = c.fresh(), kb = c.fresh(), isb = c.fresh();
  c.line("(let " + ppb + " (ptr (ptr unsigned_char)) (offset " + rhs + " 0))");
  c.line("(let " + pb + " (ptr unsigned_char) (load (ptr unsigned_char) " + ppb + "))");
  c.line("(let " + kpb + " (ptr unsigned_char) (offset " + pb + " -" + std::to_string(kKindBeforeObject) + "))");
  c.line("(let " + kb + " unsigned_char (load unsigned_char " + kpb + "))");
  c.line("(let " + isb + " bool (eq unsigned_char " + kb + " (const unsigned_char " + num(kGcStr) + ")))");
  c.line("(if " + isb + " (then");
  const std::string lpa = c.fresh(), la = c.fresh(), lpb = c.fresh(), lb = c.fresh(), lneq = c.fresh();
  c.line("(let " + lpa + " (ptr " + w + ") (offset " + pa + " 0))");
  c.line("(let " + la + " " + w + " (load " + w + " " + lpa + "))");
  c.line("(let " + lpb + " (ptr " + w + ") (offset " + pb + " 0))");
  c.line("(let " + lb + " " + w + " (load " + w + " " + lpb + "))");
  c.line("(let " + lneq + " bool (ne " + w + " " + la + " " + lb + "))");
  c.line("(if " + lneq + " (then");
  give_bool(false);
  c.line("))");
  const std::string lzero = c.fresh();
  c.line("(let " + lzero + " bool (eq " + w + " " + la + " " + wconst(0) + "))");
  c.line("(if " + lzero + " (then");
  give_bool(true);
  c.line("))");
  const std::string dpa = c.fresh(), da = c.fresh(), dpb = c.fresh(), db = c.fresh();
  c.line("(let " + dpa + " (ptr (ptr unsigned_char)) (offset " + pa + " " + num(2 * g_pointer_bytes) + "))");
  c.line("(let " + da + " (ptr unsigned_char) (load (ptr unsigned_char) " + dpa + "))");
  c.line("(let " + dpb + " (ptr (ptr unsigned_char)) (offset " + pb + " " + num(2 * g_pointer_bytes) + "))");
  c.line("(let " + db + " (ptr unsigned_char) (load (ptr unsigned_char) " + dpb + "))");
  const std::string b0a = c.fresh(), b0b = c.fresh(), b0neq = c.fresh();
  c.line("(let " + b0a + " unsigned_char (load unsigned_char " + da + "))");
  c.line("(let " + b0b + " unsigned_char (load unsigned_char " + db + "))");
  c.line("(let " + b0neq + " bool (ne unsigned_char " + b0a + " " + b0b + "))");
  c.line("(if " + b0neq + " (then");
  give_bool(false);
  c.line("))");
  const std::string lone = c.fresh();
  c.line("(let " + lone + " bool (eq " + w + " " + la + " " + wconst(1) + "))");
  c.line("(if " + lone + " (then");
  give_bool(true);
  c.line("))");
  const std::string last = c.fresh(), epa = c.fresh(), epb = c.fresh(), bla = c.fresh(), blb = c.fresh(), blneq = c.fresh();
  c.line("(let " + last + " " + w + " (wsub " + w + " " + la + " " + wconst(1) + "))");
  c.line("(let " + epa + " (ptr unsigned_char) (offset " + da + " " + last + "))");
  c.line("(let " + epb + " (ptr unsigned_char) (offset " + db + " " + last + "))");
  c.line("(let " + bla + " unsigned_char (load unsigned_char " + epa + "))");
  c.line("(let " + blb + " unsigned_char (load unsigned_char " + epb + "))");
  c.line("(let " + blneq + " bool (ne unsigned_char " + bla + " " + blb + "))");
  c.line("(if " + blneq + " (then");
  give_bool(false);
  c.line("))");
  const std::string ltwo = c.fresh();
  c.line("(let " + ltwo + " bool (eq " + w + " " + la + " " + wconst(2) + "))");
  c.line("(if " + ltwo + " (then");
  give_bool(true);
  c.line("))");
  close_ifs(c, 6);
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
  const std::size_t from = c.body.size();
  // the type facts: an operand proved a Float leaves out the integer path, one proved a small integer its test; with both
  // proved, ==, !=, &, | and ^ always take the inline path (`always`: no slow path)
  const bool test_a = c.ty_a != kTySmall, test_b = !k && c.ty_b != kTySmall;
  const bool open = test_a || test_b;
  bool always = false;
  std::string va, vb;
  if (c.ty_a != kTyFlt && (k || c.ty_b != kTyFlt) && !c.ints_done && (!open || int_inline_here(c))) {
    va = load_word(c, lhs);
    vb = k ? wconst(static_cast<long long>(static_cast<unsigned long long>(*known) << 1) | 1) : load_word(c, rhs);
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
      cmp_give(c, r, dst, cmp, done);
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
  if (!always && (op == kOpEq || op == kOpNeq) && !k && !g_compact && !g_rc_counts &&
      g_value_bytes == g_pointer_bytes && c.ty_a != kTySmall && c.ty_b != kTySmall &&
      c.ty_a != kTyFlt && c.ty_b != kTyFlt &&
      ary_operand_core(c.sh, "==") && (op == kOpEq || ary_operand_core(c.sh, "!="))) {
    emit_str_eq_fast(c, op, dst, lhs, rhs, va, vb, done, cmp);
  }
  if (op == kOpDiv && !always) {
    if (k) always = emit_flt_op(c, op, dst, lhs, std::string(), *known, done, cmp);
    else always = emit_flt_op(c, op, dst, lhs, rhs, 0, done, cmp);
  }
  if (!always) {
    slow_rare(c, op, from);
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

// JUMP_THREAD: `a && b`, `a || b` and the conditions made of them jump to a test of the register the jump just tested. Such a
// JMPIF or JMPNOT goes where that test sends it: to its target when both are the same opcode, else past it. Only forward (the
// loop analyses find a loop by its back edge) and only between pcs the same catch ranges hold.
void thread_jumps(const mrb::Irep &irep, std::vector<mrb::Insn> &insns) {
  std::map<std::size_t, std::size_t> at;
  for (std::size_t i = 0; i < insns.size(); ++i) at[insns[i].pc] = i;
  auto same_ranges = [&](std::size_t p, std::size_t q) {
    for (const mrb::Catch &h : irep.catches) {
      if ((h.begin <= p && p < h.end) != (h.begin <= q && q < h.end)) return false;
    }
    return true;
  };
  auto test = [](int op) { return op == mrb::OP_JMPIF || op == mrb::OP_JMPNOT; };
  // (from the end: a target is threaded already)
  for (std::size_t i = insns.size(); i-- > 0;) {
    mrb::Insn &in = insns[i];
    if (!test(in.op)) continue;
    const std::size_t to = jump_target(in, s16(in.args.at(1)));
    const auto hit = at.find(to);
    if (to <= in.pc || hit == at.end()) continue;
    const mrb::Insn &next = insns[hit->second];
    if (!test(next.op) || next.args.at(0) != in.args.at(0)) continue;
    const std::size_t past = next.pc + next.len;
    const std::size_t dest = next.op == in.op ? jump_target(next, s16(next.args.at(1))) : past;
    const std::size_t off = dest - (in.pc + in.len);
    if (dest <= to || off > 32767 || !same_ranges(in.pc, to) || !same_ranges(in.pc, dest)) continue;
    in.args[1] = static_cast<std::uint32_t>(off);
  }
}

#include "mrb_lower_redef.hpp"  // CORE_REDEF_LOWER

// The instructions of an irep (mrb::decode_iseq), with `Kernel.name(...)` / `::Kernel.name(...)` of a module function that
// ignores self (raise, format, puts, Integer, ...) made a self call: a SEND of it whose receiver is the Kernel constant
// (the nearest write of R[a] is a GETCONST or GETMCNST of :Kernel, no jump landing between it and the call) becomes the
// SSEND of the same operands, which the lowering runs as the Kernel function.
// Cached decode_lowered results per irep for the current lowering/report pass.
std::unordered_map<const mrb::Irep *, std::vector<mrb::Insn>> g_decode_cache;
// The set of block ireps in the current program (populated after collect): upvar scans only need to descend into blocks,
// never into child class or method bodies (which start fresh lexical scopes).
std::unordered_set<const mrb::Irep *> g_block_ireps;

// BODY_NOTES: what a body holds, noted once when it is decoded (decode_lowered), so that a pass over the whole program
// that asks one thing of every body leaves out the bodies that cannot answer it. A note may say more than the body holds
// and never less: a clear bit proves that the body has no such instruction, a set bit only tells the pass to look. A note
// decides nothing: the pass that reads one does for a body with the bit what it did before, and for one without what the
// whole scan of that body came to (nothing).
struct BodyNotes {
  std::uint64_t ops[4] = {0, 0, 0, 0};  // the opcodes of its instructions, as decode_lowered gives them
  // the names its sends call, and those of its ADD, SUB, MUL and DIV (+ - * /: opsend_name), one bit a name (name_note)
  std::uint64_t sends = 0;
  std::uint64_t consts = 0;  // the names its GETCONST and GETMCNST read, the same way
  bool has(int op) const { return ((ops[(static_cast<unsigned>(op) >> 6) & 3] >> (static_cast<unsigned>(op) & 63)) & 1) != 0; }
};
// The bit of a name in BodyNotes::sends (several names share a bit).
std::uint64_t name_note(const std::string &name) {
  std::uint32_t h = 2166136261u;
  for (const char ch : name) h = (h ^ static_cast<unsigned char>(ch)) * 16777619u;
  return std::uint64_t{1} << ((h ^ (h >> 16)) & 63);
}
std::unordered_map<const mrb::Irep *, BodyNotes> g_body_notes;  // by body, as g_decode_cache
// (MRBBC_NO_BODY_NOTES: every body has every note, so no pass leaves one out; the IR is the same with it, which
// tests/mrbbc/lower/run.sh checks)
const bool g_body_notes_on = std::getenv("MRBBC_NO_BODY_NOTES") == nullptr;

struct DecodeCacheGuard {
  DecodeCacheGuard() {
    g_decode_cache.clear();
    g_body_notes.clear();
    g_block_ireps.clear();
  }
  ~DecodeCacheGuard() {
    g_decode_cache.clear();
    g_body_notes.clear();
    g_block_ireps.clear();
  }
};

void populate_block_ireps(const Shared &sh) {
  g_block_ireps.clear();
  g_block_ireps.reserve(sh.blocks.size());
  for (const mrb::Irep *b : sh.blocks) g_block_ireps.insert(b);
}

const std::vector<mrb::Insn> &decode_lowered(const mrb::Irep &irep) {
  auto it = g_decode_cache.find(&irep);
  if (it != g_decode_cache.end()) return it->second;
  std::vector<mrb::Insn> insns = mrb::decode_iseq(irep);
  static const char *const fns[] = {"Array", "Complex", "Float", "Hash", "Integer", "Rational", "String", "abort", "at_exit",
                                    "catch", "exit", "exit!", "fail", "format", "lambda", "loop", "p", "pp", "print", "printf",
                                    "proc", "putc", "puts", "raise", "rand", "sleep", "sprintf", "srand", "throw", "warn"};
  for (std::size_t i = 0; i < insns.size(); ++i) {
    mrb::Insn &in = insns[i];
    if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SENDB) continue;
    if (in.args.size() < 2 || in.args[1] >= irep.syms.size()) continue;
    const std::string &nm = irep.syms[in.args[1]];
    bool known = false;
    for (const char *f : fns) known = known || nm == f;
    if (!known) continue;
    const std::uint32_t reg = in.args[0];
    std::size_t j = i;
    bool is_kernel = false;
    while (j > 0) {
      const mrb::Insn &w = insns[--j];
      if (is_jump_op(w.op)) break;
      if (w.op == mrb::OP_EXT1 || w.op == mrb::OP_EXT2 || w.op == mrb::OP_EXT3 || w.args.empty()) continue;
      if (w.args[0] > reg) continue;
      if (w.args[0] == reg && (w.op == mrb::OP_GETCONST || w.op == mrb::OP_GETMCNST) && w.args.size() >= 2 &&
          w.args[1] < irep.syms.size() && irep.syms[w.args[1]] == "Kernel")
        is_kernel = true;
      break;
    }
    if (!is_kernel) continue;
    for (const mrb::Insn &jmp : insns) {
      if (jmp.op != mrb::OP_JMP && jmp.op != mrb::OP_JMPUW && jmp.op != mrb::OP_JMPIF && jmp.op != mrb::OP_JMPNOT && jmp.op != mrb::OP_JMPNIL) continue;
      const std::uint32_t off = (jmp.op == mrb::OP_JMP || jmp.op == mrb::OP_JMPUW) ? jmp.args.at(0) : jmp.args.at(1);
      const std::size_t t = jump_target(jmp, s16(off));
      if (t > insns[j].pc && t <= in.pc) is_kernel = false;
    }
    if (!is_kernel) continue;
    in.op = in.op == mrb::OP_SEND ? mrb::OP_SSEND : in.op == mrb::OP_SEND0 ? mrb::OP_SSEND0 : mrb::OP_SSENDB;
    in.name = mrb::op_name(in.op);
    in.kernel = true;
  }
  redef_expand(irep, insns);  // CORE_REDEF_LOWER
  if (g_kw_rebuild_elide) elide_kw_rebuild(irep, insns);
  if (g_jump_thread) thread_jumps(irep, insns);
  BodyNotes notes;
  for (const mrb::Insn &in : insns) {
    notes.ops[(static_cast<unsigned>(in.op) >> 6) & 3] |= std::uint64_t{1} << (static_cast<unsigned>(in.op) & 63);
    const char *const op = in.op == mrb::OP_ADD ? "+" : in.op == mrb::OP_SUB ? "-" : in.op == mrb::OP_MUL ? "*" : in.op == mrb::OP_DIV ? "/" : nullptr;
    if (op != nullptr) notes.sends |= name_note(op);
    const bool cnst = in.op == mrb::OP_GETCONST || in.op == mrb::OP_GETMCNST;
    if (!cnst && !is_send(in.op)) continue;
    std::uint64_t &names = cnst ? notes.consts : notes.sends;
    if (in.args.size() >= 2 && in.args[1] < irep.syms.size()) names |= name_note(irep.syms[in.args[1]]);
    else notes.sends = notes.consts = ~std::uint64_t{0};  // (a name that does not read: any)
  }
  if (!g_body_notes_on) notes.ops[0] = notes.ops[1] = notes.ops[2] = notes.ops[3] = notes.sends = notes.consts = ~std::uint64_t{0};
  g_body_notes[&irep] = notes;
  return g_decode_cache.emplace(&irep, std::move(insns)).first->second;
}

// The notes of a body (BODY_NOTES).
const BodyNotes &body_notes(const mrb::Irep &irep) {
  decode_lowered(irep);
  return g_body_notes.at(&irep);
}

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

// A data item holding the bytes of s and a NUL: (data "NAME" (const (array N (const char))) (string "...")).
void add_data(Shared &sh, const std::string &name, const std::string &bytes) {
  sh.data << "(data \"" << name << "\" (const (array " << bytes.size() + 1 << " (const char))) (string \"" << pathb_text::ir_escape(bytes)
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
// The full name a CLASS or MODULE in a class body gives when its cbase is nil: the body's lexical scope and the name. The
// runtime keeps the string only when the outer class's name makes it (mrbbc_class_in), so a wrong guess costs nothing.
std::string class_full_guess(Shared &sh, const mrb::Irep &irep, Kind kind, const std::string &name) {
  if (kind != Kind::Class) return std::string();
  const auto lx = sh.lexical.find(&irep);
  if (lx == sh.lexical.end() || lx->second.empty() || lx->second.find("<<") != std::string::npos) return std::string();
  return lx->second + "::" + name;
}

std::string symbol_data(Shared &sh, const std::string &name) {
  auto it = sh.symbols.find(name);
  if (it != sh.symbols.end()) return it->second;
  std::string item = "mrbbc_sym" + std::to_string(sh.symbols.size());
  sh.symbols[name] = item;
  add_data(sh, item, name);
  return item;
}

std::string sym_id_register(Shared &sh, const std::string &name) {
  const std::string item = g_strip_symtab ? name : symbol_data(sh, name);
  auto it = sh.sym_ids.find(name);
  if (it == sh.sym_ids.end()) {
    it = sh.sym_ids.emplace(name, static_cast<int>(sh.sym_id_items.size())).first;
    sh.sym_id_items.push_back(item);
  }
  return "(const int \001" + std::to_string(it->second) + "\001)";
}

// A name argument of a call that has a *_i form (sym_fn): the address of its string, or under --sym-ids its index into
// mrbbc_symtab. The index is a marker here (\001 never appears in IR text, ir_escape escapes it); number_sym_ids renumbers
// the markers by use count, so the most used names get the smallest indexes (a 16-bit Thumb movs below 256).
std::string sym_arg(Shared &sh, const std::string &name) {
  if (g_strip_symtab) {
    if (!g_no_sym_names && !name.empty() && name[0] != '@') symbol_data(sh, name);
    return sym_id_register(sh, name);
  }
  const std::string item = symbol_data(sh, name);
  if (!g_sym_ids) return "@\"" + item + "\"";
  return sym_id_register(sh, name);
}

// The runtime call that takes sym_arg's names.
std::string sym_fn(const std::string &fn) { return g_sym_ids ? fn + "_i" : fn; }
std::string sym_ns_arg(Shared &sh, const std::string &name) {
  return g_no_sym_names ? sym_arg(sh, name) : "@\"" + symbol_data(sh, name) + "\"";
}
// Whether a send may be mrbbc_send_ic: it needs the inline cache and the name as a string, and a module's numbers are not
// the dispatcher's.
// mrbbc_respond_to's count of arguments, with the check of --literal-respond-to
std::string respond_count(unsigned n) { return "(const long " + std::to_string(g_literal_respond_to ? n | 4 : n) + ")"; }
// COMPACT: whether the words of the Symbol literals are filled in at the program's start (sym_cells_fill). A module's names
// are in no table of its own, and an index past the names (--strip-symtab) has none.
bool sym_cells_filled() { return g_compact && g_sym_ids && !g_strip_symtab && !g_module_mode; }
bool compact_sends() { return g_compact && !g_no_ic && !g_no_sym_names && !g_module_mode; }
std::string sym_ns_fn(const std::string &fn) { return g_no_sym_names ? fn + "_i" : fn; }


// String-only name argument and call for ops that still need the C string under --strip-symtab (constants, globals, defs).
std::string sym_str_arg(Shared &sh, const std::string &name) {
  if (g_no_sym_names) {
    symbol_data(sh, name);
    sh.str_sym_names.insert(name);
    return sym_arg(sh, name);
  }
  return g_strip_symtab ? "@\"" + symbol_data(sh, name) + "\"" : sym_arg(sh, name);
}
std::string sym_str_fn(const std::string &fn) {
  return (g_sym_ids && (!g_strip_symtab || g_no_sym_names)) ? fn + "_i" : fn;
}
// The selector of a send through the shared dispatcher (mrbbc_find_and_call*): under --sym-ids its index into
// mrbbc_symtab, which the runtime matches against a method table's rows without comparing names.
std::string sym_send_arg(Shared &sh, const std::string &name) {
  return g_no_sym_names ? sym_arg(sh, name) : sym_str_arg(sh, name);
}
std::string sym_send_fn(const std::string &fn) { return g_no_sym_names ? fn + "_i" : sym_str_fn(fn); }

std::string sym_cstr(Shared &sh, const std::string &name) {
  if (g_no_sym_names) sh.str_sym_names.insert(name);
  return "@\"" + symbol_data(sh, name) + "\"";
}
std::string sym_iv_arg(Shared &sh, const std::string &name) {
  return (g_strip_symtab && sh.keep_names.count(name) != 0) ? sym_str_arg(sh, name) : sym_arg(sh, name);
}
std::string sym_iv_fn(const Shared &sh, const std::string &name, const std::string &fn) {
  return (g_strip_symtab && sh.keep_names.count(name) != 0) ? sym_str_fn(fn) : sym_fn(fn);
}

// A string literal's bytes as a data item, shared by every literal with the same bytes (the runtime copies or freezes it).
std::string string_data(Shared &sh, const std::string &bytes) {
  auto it = sh.strings.find(bytes);
  if (it != sh.strings.end()) return it->second;
  const std::string item = "mrbbc_str" + std::to_string(sh.serial++);
  sh.strings[bytes] = item;
  add_data(sh, item, bytes);
  return item;
}

// `then` when id is one of the method numbers ids. Past a few, one search of their table (mrbbc_id_in), shared by every site
// with the same set, instead of a comparison for each: a name with many methods has such a set at every site that calls it.
void emit_id_in(Ctx &c, const std::string &id, std::vector<int> ids, const std::string &then) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (ids.size() <= 4) {
    for (int m : ids) {
      const std::string h = c.fresh();
      c.line("(let " + h + " bool (eq int " + id + " (const int " + num(m) + ")))");
      c.line("(if " + h + " (then " + then + "))");
    }
    return;
  }
  std::string bytes;
  for (int m : ids)
    for (int k = 0; k < 4; ++k) bytes += static_cast<char>((static_cast<unsigned>(m) >> (8 * k)) & 255);
  const std::string r = c.fresh(), h = c.fresh();
  c.line("(let " + r + " int (call int &\"mrbbc_id_in\" " + id + " @\"" + string_data(c.sh, bytes) + "\" (const long " +
         num(static_cast<long long>(ids.size())) + ")))");
  c.line("(let " + h + " bool (ne int " + r + " (const int 0)))");
  c.line("(if " + h + " (then " + then + "))");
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
  MRBBC_LIT_SETCONST_, MRBBC_LIT_SETCONST_OBJ_, MRBBC_LIT_SETCONST_ROM_, MRBBC_LIT_SETCONST_OBJ_ROM_, MRBBC_LIT_CSLOT_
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
// Keep the definition sites separate, but put their rows in one array pair so consecutive installations can share a run.
std::string def_table(Shared &sh, const std::vector<DefRow> &rows) {
  const std::size_t start = sh.def_names.size();
  for (const DefRow &r : rows) {
    if (g_no_sym_names) {
      sym_id_register(sh, r.name);
      sh.def_names.push_back(r.name);
    } else {
      sh.def_names.push_back(symbol_data(sh, r.name));
    }
    const unsigned w = static_cast<unsigned>(r.id) | static_cast<unsigned>(r.flags) << 14;
    sh.def_info += static_cast<char>(w & 0xff);
    sh.def_info += static_cast<char>(w >> 8);
    sh.def_info += static_cast<char>(static_cast<signed char>(r.min));
    sh.def_info += static_cast<char>(static_cast<signed char>(r.max));
  }
  return "@\"mrbbc_defn\" @\"mrbbc_defi\" (const long " + std::to_string(start) + ") (const long " + std::to_string(rows.size()) + ")";
}

// The list a def table of a body extends (DEF_ROM's chain): how 0 the class body's class, 1 and 4 its singleton methods, 2
// Object's, 3 a class block's class. A wrong guess only costs the node its place: mrbbc_def_rom checks the list.
std::string def_rom_chain(const Shared &sh, const mrb::Irep &irep, int how) {
  if (how == 2) return "Object";
  const auto lx = sh.lexical.find(&irep);
  const std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
  if (how == 3 || scope.empty()) {
    std::ostringstream k;  // (a key only: an address has no IrText form)
    k << "#" << static_cast<const void *>(&irep);
    return k.str();
  }
  if (how == 4) return scope + "::<<";
  return scope;  // (a `class << self` body's scope is "Outer::<<" already)
}

// The call that defines a def table's rows on R0 (how: mrbbc_def_table_slice's). Under DEF_ROM the rows are a run node of the
// static data (def_rom_data), which mrbbc_def_rom links into the list in place when the list is the one the node follows.
std::string def_rows_call(Ctx &c, Shared &sh, int how, const std::vector<DefRow> &rows, const std::string &mode) {
  if (!g_def_rom) {
    return "(eval (call void &\"mrbbc_def_table_slice\" " + c.reg(0) + " " + def_table(sh, rows) + " " + mode + " (const int " +
           std::to_string(how) + ")))";
  }
  const std::size_t start = sh.def_names.size();
  if (start + rows.size() > 0xffff) {  // (a node's first row is a 16-bit index)
    return "(eval (call void &\"mrbbc_def_table_slice\" " + c.reg(0) + " " + def_table(sh, rows) + " " + mode + " (const int " +
           std::to_string(how) + ")))";
  }
  def_table(sh, rows);
  const std::string node = "mrbbc_drom" + std::to_string(sh.def_rom_sites.size());
  const int vis = how == 4 ? 0 : c.vis_guess;
  sh.def_rom_sites.push_back(
      {&c.irep, c.pc, def_rom_chain(sh, c.irep, how), vis, start, rows.size(), vis, vis, 0, c.reg(0), mode, how});
  // (def_rom_data puts the node of the site's group and the site's place in it in place of the markers)
  const std::string k = std::to_string(sh.def_rom_sites.size() - 1);
  return "(eval (call void &\"mrbbc_def_rom\" " + c.reg(0) + " @\"mrbbc_drom\002" + k + "\002\" " + mode + " (const int " +
         std::to_string(how) + ") (const long \003" + k + "\003) (const long " + std::to_string(rows.size()) + ") (const int " +
         std::to_string(vis) + ")))";
}

const mrb::Irep &child_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc);  // (below)
const std::string &sym_at(const mrb::Irep &irep, std::uint32_t i, std::size_t pc);  // (below)
std::string cref_last(const std::string &cref);  // (below)
bool loadi_value(const mrb::Insn &in, long long &v);  // (below)

// CONST_ROM: the word of the literal a register holds when its value is an immediate of the value layout (a small Integer,
// nil, true or false), for a constant set to it; false for another value, or when the layout has no such words.
bool const_rom_word(long long v, bool is_int, std::uint64_t &w) {
  if (!word_layout()) return false;
  if (!is_int) {
    w = static_cast<std::uint64_t>(v);
    return true;
  }
  if (v < small_min() || v > small_max()) return false;
  w = (static_cast<std::uint64_t>(v) << 1) | 1;
  if (g_value_bytes == 4) w &= 0xffffffffu;
  return true;
}

// Whether a SETCONST in this body can take a static node (CONST_ROM): the constants of a class body (not a `class << self`
// one) or of the top level, under --sym-ids (the node names its constant by static symbol) and not in module mode.
bool const_rom_body(const Shared &sh, const mrb::Irep &irep, Kind kind) {
  if (!g_const_rom || !g_sym_ids || (g_strip_symtab && !g_no_sym_names) || g_module_mode || !word_layout()) return false;
  if (kind == Kind::Main) return true;
  return kind == Kind::Class && sh.sclass_self.count(&irep) == 0 && sh.sclass_bodies.count(&irep) == 0;
}

// Whether a CONST_ROM node's name keeps its string under --no-sym-names. A constant is found by its string where a read, the
// host (keep_names) or a runtime name says it, and each of those keeps the string itself; a program that reaches constants by
// names not in it (one of these calls, in any irep) keeps every constant's.
bool const_names_read(Shared &sh) {
  static const std::set<std::string> kConstCalls = {
      "const_get", "const_defined?", "const_missing", "const_set", "const_source_location", "constants", "remove_const",
      "private_constant", "public_constant", "deprecate_constant", "autoload", "autoload?", "const_added"};
  if (!g_no_sym_names || sh.root == nullptr) return true;
  if (sh.consts_by_name < 0) {
    std::function<bool(const mrb::Irep &)> calls = [&](const mrb::Irep &irep) {
      for (const std::string &sym : irep.syms)
        if (kConstCalls.count(sym) != 0) return true;
      for (const mrb::Pool &p : irep.pool)
        if (p.kind == mrb::Pool::Kind::Str && kConstCalls.count(p.s) != 0) return true;
      for (const auto &child : irep.reps)
        if (calls(child)) return true;
      return false;
    };
    sh.consts_by_name = calls(*sh.root) ? 1 : 0;
  }
  return sh.consts_by_name != 0;
}

// A new CONST_ROM node for Syms[name] = word in the body: its index in mrbbc_crom.
std::size_t const_rom_site(Shared &sh, const mrb::Irep &irep, Kind kind, std::size_t pc, const std::string &name,
                           std::uint64_t word) {
  std::string chain = "Object";
  if (kind != Kind::Main) {
    const auto lx = sh.lexical.find(&irep);
    chain = lx == sh.lexical.end() || lx->second.empty() ? "#" + std::to_string(reinterpret_cast<std::uintptr_t>(&irep))
                                                          : lx->second;
  }
  if (const_names_read(sh)) {
    symbol_data(sh, name);
    if (g_no_sym_names) sh.str_sym_names.insert(name);
  }
  if (g_sym_ids) sym_id_register(sh, name);
  sh.const_rom_sites.push_back({&irep, pc, chain, name, word});
  return sh.const_rom_sites.size() - 1;
}

bool const_rom_strings_kept(Shared &sh, const std::string &cname, bool hash);  // (below)

// o and the objects its items are, the items' first (a record points only at ones before it); o's index
long rom_obj_push(Shared &sh, Shared::RomObj &o) {
  for (Shared::RomItem &it : o.items) {
    if (it.sub >= 0) it.sub = rom_obj_push(sh, o.subs[static_cast<std::size_t>(it.sub)]);
    if (!it.sym.empty() && g_sym_ids) sym_id_register(sh, it.sym);
  }
  o.subs.clear();
  sh.rom_objs.push_back(std::move(o));
  return static_cast<long>(sh.rom_objs.size()) - 1;
}

// A CONST_ROM node whose value is the static object o
std::size_t const_rom_obj_site(Shared &sh, const mrb::Irep &irep, Kind kind, std::size_t pc, const std::string &name,
                               Shared::RomObj o) {
  const std::size_t node = const_rom_site(sh, irep, kind, pc, name, 0);
  sh.const_rom_sites[node].obj = rom_obj_push(sh, o);
  return node;
}

// CONST_ROM: the frozen literal a SETCONST at idx sets, when the instructions just before it make one: a STRING, ARRAY or
// HASH of R[a] followed by `R[a].freeze`, or an FSTRING, whose items are the immediates their registers were loaded with
// (an Integer, nil, true, false or a Symbol, found back to the register's load with nothing in between that calls). The
// guess is the runtime's to check (mrbbc_setconst_rom compares the object it is given).
bool const_rom_object_simple(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                             const std::set<std::size_t> &landing, std::size_t idx, Shared::RomObj &out) {
  const std::string cname = sym_at(irep, insns[idx].args[1], insns[idx].pc);
  if (!word_layout() || g_value_bytes != g_pointer_bytes || idx < 1) return false;
  const std::uint32_t r = insns[idx].args[0];
  auto plain = [&](std::size_t i) { return insns[i].ext == 0 && landing.count(insns[i].pc) == 0; };
  if (!plain(idx)) return false;
  std::size_t ctor = idx - 1;
  const mrb::Insn &f = insns[ctor];
  if (f.op == mrb::OP_FSTRING) {
    if (f.args[0] != r) return false;
  } else {
    if (idx < 2 || !plain(ctor) || f.args.empty() || f.args[0] != r) return false;
    const bool freeze =
        (f.op == mrb::OP_SEND0 || (f.op == mrb::OP_SEND && f.args[2] == 0)) && sym_at(irep, f.args[1], f.pc) == "freeze";
    if (!freeze) return false;
    ctor = idx - 2;
  }
  const mrb::Insn &k = insns[ctor];
  if (!plain(ctor) || k.args.empty() || k.args[0] != r) return false;
  // the immediate register reg holds before instruction at
  auto item = [&](std::size_t at, std::uint32_t reg, Shared::RomItem &it) {
    for (std::size_t i = at; i-- > 0 && at - i <= 64;) {
      const mrb::Insn &w = insns[i];
      if (w.ext != 0 || landing.count(insns[i + 1].pc) != 0) return false;
      switch (w.op) {
        case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB:
        case mrb::OP_SUPER: case mrb::OP_BLKCALL: case mrb::OP_EXEC: case mrb::OP_JMP: case mrb::OP_JMPIF: case mrb::OP_JMPNOT:
        case mrb::OP_JMPNIL:
          return false;
        default:
          break;
      }
      if (w.args.empty() || w.args[0] != reg) continue;
      long long v = 0;
      if (loadi_value(w, v)) return const_rom_word(v, true, it.word);
      if (w.op == mrb::OP_LOADNIL) return const_rom_word(4, false, it.word);
      if (w.op == mrb::OP_LOADTRUE) return const_rom_word(20, false, it.word);
      if (w.op == mrb::OP_LOADFALSE) return const_rom_word(0, false, it.word);
      if (w.op == mrb::OP_LOADSYM) {
        it.sym = sym_at(irep, w.args[1], w.pc);
        symbol_data(sh, it.sym);
        return true;
      }
      if (w.op == mrb::OP_MOVE) {
        reg = w.args[1];
        continue;
      }
      if ((w.op == mrb::OP_STRING || w.op == mrb::OP_FSTRING) && w.args[1] < irep.pool.size() &&
          irep.pool[w.args[1]].kind == mrb::Pool::Kind::Str) {
        it.str = true;
        it.str_frozen = w.op == mrb::OP_FSTRING;
        it.bytes = irep.pool[w.args[1]].s;
        return it.str_frozen || const_rom_strings_kept(sh, cname, out.kind == 1);
      }
      if (w.op == mrb::OP_SETCONST || w.op == mrb::OP_SETGV || w.op == mrb::OP_SETIV || w.op == mrb::OP_SETCV) continue;
      return false;
    }
    return false;
  };
  out = Shared::RomObj{};
  if (k.op == mrb::OP_STRING || k.op == mrb::OP_FSTRING) {
    if (k.op != f.op && f.op == mrb::OP_FSTRING) return false;
    if (k.args[1] >= irep.pool.size() || irep.pool[k.args[1]].kind != mrb::Pool::Kind::Str) return false;
    out.kind = 2;
    out.bytes = irep.pool[k.args[1]].s;
    return !out.bytes.empty();  // (str_ascii_only writes the cache of an empty String)
  }
  if (f.op == mrb::OP_FSTRING) return false;
  std::uint32_t src = 0, n = 0;
  if (k.op == mrb::OP_ARRAY || k.op == mrb::OP_ARRAY2) {
    src = k.op == mrb::OP_ARRAY ? k.args[0] : k.args[1];
    n = k.op == mrb::OP_ARRAY ? k.args[1] : k.args[2];
    out.kind = 0;
  } else if (k.op == mrb::OP_HASH) {
    src = k.args[0];
    n = 2 * k.args[1];
    if (k.args[1] >= 16) return false;  // (a Hash of 16 keys or more indexes itself on a lookup: mrbrt.c's HASH_INDEX_MIN)
    out.kind = 1;
  } else {
    return false;
  }
  for (std::uint32_t j = 0; j < n; ++j) {
    Shared::RomItem it;
    if (!item(ctor, src + j, it)) return false;
    if (it.str && out.kind == 1 && j % 2 == 0) return false;  // (a String key is a frozen copy of the literal)
    out.items.push_back(it);
  }
  return true;
}

bool rom_lit_object(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                    const std::set<std::size_t> &landing, std::size_t idx, Shared::RomObj &out);  // (ROM_LIT, below)

bool const_rom_object(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns,
                      const std::set<std::size_t> &landing, std::size_t idx, Shared::RomObj &out) {
  return const_rom_object_simple(sh, irep, insns, landing, idx, out) || rom_lit_object(sh, irep, insns, landing, idx, out);
}

// The order the boot runs the sites of a body in: the bodies the EXECs of the class bodies run, in pc order from the top level,
// then the sites of the bodies it does not reach (blocks), in the order given. at: a site's body and pc, its index.
std::vector<std::size_t> boot_order(const mrb::Irep &root, std::size_t n,
                                    const std::multimap<std::pair<const mrb::Irep *, std::size_t>, std::size_t> &at) {
  std::vector<std::size_t> order;
  std::vector<bool> placed(n, false);
  std::set<const mrb::Irep *> seen;
  std::function<void(const mrb::Irep &)> walk = [&](const mrb::Irep &irep) {
    if (!seen.insert(&irep).second) return;
    for (const mrb::Insn &in : decode_lowered(irep)) {
      for (auto r = at.equal_range({&irep, in.pc}); r.first != r.second; ++r.first) {
        if (!placed[r.first->second]) order.push_back(r.first->second);
        placed[r.first->second] = true;
      }
      if (in.op == mrb::OP_EXEC) walk(child_at(irep, in.args[1], in.pc));
    }
  };
  walk(root);
  for (std::size_t i = 0; i < n; ++i)
    if (!placed[i]) order.push_back(i);
  return order;
}

// CONST_ROM's frozen literals: each a static object, the last 8 bytes of a GCHdr (its size, its kind, the flags marked, frozen
// and stack, a stuck count) then mrbrt.c's MAry, MHash or MStr as the layout says, then its items (a Hash's keys, then its
// values) or its bytes. A Symbol's word assumes the runtime's SYM_STATIC_BASE of the pointer size (0x8000 for 4-byte
// pointers, a microcontroller's): another runtime finds the words differ and keeps its own object. The layout the lowering
// assumed: the runtime takes no object when it is not its own (mrbbc_crom_init).
std::vector<long> const_rom_objects(Shared &sh) {
  const long L = g_pointer_bytes, P = g_pointer_bytes, V = g_value_bytes;
  auto up = [](long x, long a) { return (x + a - 1) / a * a; };
  const long amax = std::max(L, std::max(P, V));
  // MAry {len, cap, items, fd}
  const long a_items = 2 * L, a_fd = a_items + P, a_size = up(a_fd + P, amax);
  // MHash {len, cap, keys, vals, dflt, cls, idx, idx_cap, idx_n, fl (has_dflt, ident, idx_off)}
  const long h_keys = 2 * L, h_vals = h_keys + P, h_dflt = up(h_vals + P, V), h_cls = up(h_dflt + V, P), h_idx = h_cls + P,
             h_icap = up(h_idx + P, L), h_in = h_icap + L, h_fl = up(h_in + L, 4), h_size = up(h_fl + 4, amax);
  // MStr {len, cap, p, enc, ascii_len, inline_buf}
  const long s_cap = L, s_p = up(s_cap + P, P), s_enc = s_p + P, s_alen = up(s_enc + 1, L), s_buf = s_alen + L;
  const unsigned long long base = P == 4 ? 0x8000ULL : 0x10000000ULL;
  const std::string vty = V == 4 ? "int" : "long_long";
  auto wv = [&](std::uint64_t w) {
    return V == 4 ? static_cast<long long>(static_cast<std::int32_t>(static_cast<std::uint32_t>(w))) : static_cast<long long>(w);
  };
  // a record: the header's tail (size, kind, flags marked (1), frozen (2) and stack (0x20), a stuck count), then the items
  auto record = [&](IrText &g, const std::string &name, long size, long payload, int kind, bool frozen) {
    g << "(global \"" << name << "\" (const (array " << size << " char)) " << size << " 8 (static) (init"
      << " (scalar 0 int (const int " << payload << ")) (scalar 4 unsigned_char (const unsigned_char " << kind << "))"
      << " (scalar 5 unsigned_char (const unsigned_char " << (frozen ? 35 : 33) << ")) (scalar 6 short (const short -512))";
  };
  auto str_record = [&](const std::string &name, const std::string &bytes, bool frozen) {
    IrText g;
    const long n = static_cast<long>(bytes.size());
    bool ascii = true;
    for (unsigned char ch : bytes) ascii = ascii && ch < 0x80;
    const std::string pty = P == 4 ? "int" : "long_long";
    record(g, name, up(8 + s_buf + n + 1, 8), s_buf + n + 1, 1, frozen);
    g << " (scalar 8 long (const long " << n << ")) (scalar " << 8 + s_cap << " " << pty << " (const " << pty << " " << n + 1
      << ")) (addr " << 8 + s_p << " (ptr char) @\"" << name << "\" " << 8 + s_buf << ")"
      << " (scalar " << 8 + s_alen << " long (const long " << (ascii ? n : 0L) << "))";  // (str_ascii_only's cache, set)
    for (long k = 0; k < n; ++k) {
      g << " (scalar " << 8 + s_buf + k << " unsigned_char (const unsigned_char "
        << static_cast<unsigned>(static_cast<unsigned char>(bytes[static_cast<std::size_t>(k)])) << "))";
    }
    g << "))\n";
    sh.data << g.str();
  };
  // the Strings of the Arrays and Hashes first (an object's record points only at ones before it)
  for (std::size_t o = 0; o < sh.rom_objs.size(); ++o)
    for (std::size_t i = 0; i < sh.rom_objs[o].items.size(); ++i)
      if (sh.rom_objs[o].items[i].str)
        str_record("mrbbc_cobj" + std::to_string(o) + "_" + std::to_string(i), sh.rom_objs[o].items[i].bytes,
                   sh.rom_objs[o].items[i].str_frozen);
  for (std::size_t o = 0; o < sh.rom_objs.size(); ++o) {
    const Shared::RomObj &obj = sh.rom_objs[o];
    const std::string name = "mrbbc_cobj" + std::to_string(o);
    if (obj.kind == 2) {
      str_record(name, obj.bytes, true);
      continue;
    }
    const long head = obj.kind == 0 ? a_size : h_size, body = static_cast<long>(obj.items.size()) * V;
    IrText g;
    auto scalar = [&](long off, const std::string &ty, long long v) {
      g << " (scalar " << 8 + off << " " << ty << " (const " << ty << " " << v << "))";
    };
    auto addr = [&](long off, const std::string &target, long at) {
      g << " (addr " << 8 + off << " (ptr char) @\"" << target << "\" " << 8 + at << ")";
    };
    record(g, name, up(8 + head + body, 8), head + body, obj.kind == 0 ? 2 : 3, true);
    const long half = static_cast<long>(obj.items.size()) / 2;
    if (obj.kind == 0) {
      scalar(0, "long", static_cast<long long>(obj.items.size()));
      scalar(L, "long", static_cast<long long>(obj.items.size()));
      addr(a_items, name, head);
    } else {
      scalar(0, "long", half);
      scalar(L, "long", half);
      addr(h_keys, name, head);
      addr(h_vals, name, head + half * V);
      scalar(h_dflt, vty, 4);
    }
    for (std::size_t i = 0; i < obj.items.size(); ++i) {
      // (a Hash's items alternate key and value: the keys go first, then the values)
      const long slot = obj.kind == 1 ? (i % 2 == 0 ? 0 : half) + static_cast<long>(i / 2) : static_cast<long>(i);
      if (obj.items[i].str) {
        addr(head + slot * V, name + "_" + std::to_string(i), 0);
        continue;
      }
      if (obj.items[i].sub >= 0) {
        addr(head + slot * V, "mrbbc_cobj" + std::to_string(obj.items[i].sub), 0);
        continue;
      }
      std::uint64_t w = obj.items[i].word;
      if (!obj.items[i].sym.empty()) {
        const auto k = g_strip_symtab ? sh.symtab_at.find(obj.items[i].sym)
                                      : sh.symtab_at.find(symbol_data(sh, obj.items[i].sym));
        w = k == sh.symtab_at.end() ? 0 : ((base + k->second) << sym_shift()) | 2;
      }
      scalar(head + slot * V, vty, wv(w));
    }
    g << "))\n";
    sh.data << g.str();
  }
  return {a_size, a_items, h_size, h_keys, h_vals, h_dflt, h_cls, h_idx, h_fl, s_p, s_enc, s_alen, s_buf};
}

// CONST_ROM's nodes: mrbbc_crom, mrbrt.c's MConst records one after another (the name's static symbol index with the rom
// flag, the value's word, the next constant), and its init call (mrbbc_crom_init, with the record's layout as the lowering
// sees it, so a runtime of another layout takes none). A node's next is the node set before it on its chain in boot order
// (boot_order); a name the chain has already is its own next, which no list is, as def_rom_data's.
void const_rom_data(Shared &sh, const mrb::Irep &root) {
  const std::size_t n = sh.const_rom_sites.size();
  if (n == 0) return;
  const long L = g_pointer_bytes, V = g_value_bytes, P = g_pointer_bytes;
  auto up = [](long x, long a) { return (x + a - 1) / a * a; };
  const long val_off = up(L, V), next_off = up(val_off + V, P), stride = up(next_off + P, std::max(L, std::max(V, P)));
  std::multimap<std::pair<const mrb::Irep *, std::size_t>, std::size_t> at;
  for (std::size_t i = 0; i < n; ++i) at.emplace(std::make_pair(sh.const_rom_sites[i].irep, sh.const_rom_sites[i].pc), i);
  std::vector<long> next(n, -1);
  std::map<std::string, std::pair<long, std::set<std::string>>> chains;  // chain -> its last node and its names
  for (std::size_t i : boot_order(root, n, at)) {
    const Shared::ConstRomSite &site = sh.const_rom_sites[i];
    auto ch = chains.emplace(site.chain, std::make_pair(-1L, std::set<std::string>())).first;
    if (!ch->second.second.insert(site.name).second) {
      next[i] = static_cast<long>(i);
      continue;
    }
    next[i] = ch->second.first < 0 ? -1 : ch->second.first;
    ch->second.first = static_cast<long>(i);
  }
  IrText g;
  g << "(global \"mrbbc_crom\" (const (array " << n * stride << " char)) " << n * stride << " " << std::max(L, V)
    << " (static) (init";
  const std::string lty = "long", vty = V == 4 ? "int" : "long_long";
  for (std::size_t i = 0; i < n; ++i) {
    const Shared::ConstRomSite &site = sh.const_rom_sites[i];
    const long base = static_cast<long>(i) * stride;
    const auto k = g_strip_symtab ? sh.symtab_at.find(site.name)
                                  : sh.symtab_at.find(symbol_data(sh, site.name));
    // (a name with no static index gets an index past the table: the runtime takes the node for no constant)
    const unsigned long long idx = k == sh.symtab_at.end() ? std::max<std::size_t>(0xffff, sh.symtab_at.size()) : k->second;
    const long long word0 = static_cast<long long>(idx | (1ULL << (8 * L - 2)));
    const long long word = V == 4 ? static_cast<long long>(static_cast<std::int32_t>(static_cast<std::uint32_t>(site.word)))
                                  : static_cast<long long>(site.word);
    g << " (scalar " << base << " " << lty << " (const " << lty << " "
      << (L == 4 ? static_cast<long long>(static_cast<std::int32_t>(static_cast<std::uint32_t>(word0))) : word0) << "))";
    if (site.obj >= 0) g << " (addr " << base + val_off << " (ptr char) @\"mrbbc_cobj" << site.obj << "\" 8)";
    else g << " (scalar " << base + val_off << " " << vty << " (const " << vty << " " << word << "))";
    if (next[i] < 0) g << " (scalar " << base + next_off << " (ptr char) (null))";
    else g << " (addr " << base + next_off << " (ptr char) @\"mrbbc_crom\" " << next[i] * stride << ")";
  }
  g << "))\n";
  const std::vector<long> layout = const_rom_objects(sh);
  sh.data << g.str();
  IrText lt;
  lt << "(global \"mrbbc_cobj_layout\" (const (array " << layout.size() * L << " char)) " << layout.size() * L << " " << L
     << " (static) (init";
  for (std::size_t i = 0; i < layout.size(); ++i) lt << " (scalar " << i * L << " long (const long " << layout[i] << "))";
  lt << "))\n";
  sh.data << lt.str();
  const std::string init = "(eval (call void &\"mrbbc_symtab_init";
  std::size_t pos = sh.functions.find(init);
  if (pos == std::string::npos) throw std::runtime_error("CONST_ROM: the module has no mrbbc_symtab_init call");
  pos = sh.functions.find('\n', pos) + 1;
  sh.functions.insert(pos, "  (eval (call void &\"mrbbc_crom_init\" @\"mrbbc_crom\" (const long " + std::to_string(n) +
                               ") (const long " +
                               std::to_string(stride) + ") (const long " + std::to_string(val_off) + ") (const long " +
                               std::to_string(next_off) + ") @\"mrbbc_cobj_layout\"))\n");
}

// A body's instructions from one pc to another that run no code but definitions, literal loads, constant sets and the
// Whether R[a] is set again, or the body returns, before any instruction from insns[k] on reads it: a def's symbol in R[a]
// is not stored then. Only for a temporary (no closure or handler reads one), along the fall-through path, over the
// instructions a class body is made of; anything else counts as a read.
static bool def_value_dead(const std::vector<mrb::Insn> &insns, std::size_t k, std::uint32_t a, std::uint32_t nlocals) {
  if (a < nlocals) return false;
  for (; k < insns.size(); ++k) {
    const mrb::Insn &in = insns[k];
    const std::uint32_t r = in.args.empty() ? 0 : in.args[0];
    switch (in.op) {
      case mrb::OP_NOP: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_DEBUG:
        break;
      // writes R[r] and reads no register
      case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0: case mrb::OP_LOADI_1:
      case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5: case mrb::OP_LOADI_6:
      case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADL: case mrb::OP_LOADSYM:
      case mrb::OP_SYMBOL: case mrb::OP_STRING: case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE:
      case mrb::OP_LOADFALSE: case mrb::OP_GETCONST: case mrb::OP_GETGV: case mrb::OP_GETIV: case mrb::OP_TCLASS:
      case mrb::OP_OCLASS: case mrb::OP_TDEF:
        if (r == a) return true;
        break;
      case mrb::OP_MOVE:
        if (in.args[1] == a) return false;
        if (r == a) return true;
        break;
      // a call on self writes R[r] and reads only above it
      case mrb::OP_SSEND: case mrb::OP_SSEND0: case mrb::OP_SSENDB:
        if (r == a) return true;
        if (r > a) break;
        return false;
      // reads R[r] and above only
      case mrb::OP_SEND: case mrb::OP_SEND0: case mrb::OP_SENDB: case mrb::OP_ARRAY: case mrb::OP_HASH:
      case mrb::OP_SETCONST: case mrb::OP_SETIV: case mrb::OP_SCLASS: case mrb::OP_CLASS: case mrb::OP_MODULE:
      case mrb::OP_EXEC: case mrb::OP_DEF:
        if (r > a) break;
        if ((in.op == mrb::OP_SETCONST || in.op == mrb::OP_SETIV || in.op == mrb::OP_EXEC || in.op == mrb::OP_SCLASS ||
             in.op == mrb::OP_MODULE) && r != a)
          break;
        if ((in.op == mrb::OP_CLASS || in.op == mrb::OP_DEF) && r + 1 < a) break;
        return false;
      case mrb::OP_RETURN:
        return r != a;
      case mrb::OP_STOP:
        return true;
      default:
        return false;
    }
  }
  return false;
}

// Whether a freeze of an Array, Hash or String is the core's (no program body overrides freeze on them or their ancestors;
// a `class << self` method like Graphics.freeze is not in freeze_bodies).
bool core_freeze_ok(const Shared &sh) {
  if (sh.freeze_other) return false;
  for (const mrb::Irep *body : sh.freeze_bodies) {
    const auto lx = sh.lexical.find(body);
    const std::string scope = lx == sh.lexical.end() ? std::string() : lx->second;
    if (scope.empty() || scope == "Array" || scope == "Hash" || scope == "String" || scope == "Object" ||
        scope == "Kernel" || scope == "BasicObject" || scope == "Comparable" || scope == "Enumerable")
      return false;
  }
  return true;
}

// visibility and accessor calls of a class body: nothing in between can call a method, so a row's visibility set by a later
// `private :name` is the same to every observer whether it changes at the call or at the def (def_rom_fold).
bool def_rom_inert(const Shared &sh, const mrb::Irep &irep, std::size_t from, std::size_t to) {
  static const std::set<std::string> calls = {"private", "public", "protected", "attr_reader", "attr_writer", "attr_accessor"};
  static std::map<const mrb::Irep *, std::vector<mrb::Insn>> decoded;
  auto it = decoded.find(&irep);
  if (it == decoded.end()) it = decoded.emplace(&irep, decode_lowered(irep)).first;
  // a freeze of a literal Array, Hash or String (a constant's value) is the core's when the program reopens none of them
  const bool core_freeze = core_freeze_ok(sh);
  std::set<std::uint32_t> literal;  // the registers a literal Array, Hash or String was made in
  // The registers holding a constant, by its name: `Color.new(0, 0, 0)` of a native value class (a type of the C++ runtime that
  // no Ruby body reopens) runs no Ruby code.
  std::map<std::uint32_t, std::string> consts;
  auto native_value_class = [&](const std::string &name) {
    if (name != "Color" && name != "Rect" && name != "Tone") return false;
    for (const auto &[body, scope] : sh.lexical)
      if (scope == name || (scope.size() > name.size() + 2 && scope.compare(scope.size() - name.size() - 2, std::string::npos, "::" + name) == 0)) return false;
    return true;
  };
  for (const mrb::Insn &in : it->second) {
    if (in.pc <= from || in.pc >= to) continue;
    const bool makes = in.op == mrb::OP_ARRAY || in.op == mrb::OP_ARRAY2 || in.op == mrb::OP_HASH || in.op == mrb::OP_STRING ||
                       in.op == mrb::OP_FSTRING;
    switch (in.op) {
      case mrb::OP_NOP: case mrb::OP_LOADI8: case mrb::OP_LOADINEG: case mrb::OP_LOADI__1: case mrb::OP_LOADI_0:
      case mrb::OP_LOADI_1: case mrb::OP_LOADI_2: case mrb::OP_LOADI_3: case mrb::OP_LOADI_4: case mrb::OP_LOADI_5:
      case mrb::OP_LOADI_6: case mrb::OP_LOADI_7: case mrb::OP_LOADI16: case mrb::OP_LOADI32: case mrb::OP_LOADL:
      case mrb::OP_LOADSYM: case mrb::OP_SYMBOL: case mrb::OP_LOADNIL: case mrb::OP_LOADSELF: case mrb::OP_LOADTRUE: case mrb::OP_LOADFALSE:
      case mrb::OP_MOVE: case mrb::OP_STRING: case mrb::OP_FSTRING: case mrb::OP_ARRAY: case mrb::OP_ARRAY2: case mrb::OP_HASH:
      case mrb::OP_SETCONST: case mrb::OP_TCLASS: case mrb::OP_METHOD: case mrb::OP_DEF: case mrb::OP_TDEF: case mrb::OP_SDEF:
      case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3: case mrb::OP_DEBUG:
        break;
      // a constant's arithmetic (`SIZE = TILE * 3`) is the core's when the program defines no operator and no coercion
      case mrb::OP_ADD: case mrb::OP_SUB: case mrb::OP_MUL: case mrb::OP_DIV: case mrb::OP_ADDI: case mrb::OP_SUBI:
        for (const char *name : {"+", "-", "*", "/", "coerce", "to_int", "to_str", "to_ary"})
          if (sh.defined.count(name) != 0) return false;
        break;
      case mrb::OP_GETCONST: case mrb::OP_GETMCNST:  // (code runs only in a const_missing)
        if (sh.defined.count("const_missing") != 0) return false;
        break;
      case mrb::OP_SEND: case mrb::OP_SSEND: case mrb::OP_SEND0: case mrb::OP_SSEND0: {
        const std::string name = sym_at(irep, in.args[1], in.pc);
        const bool frozen_literal = name == "freeze" && (in.op == mrb::OP_SEND0 || (in.op == mrb::OP_SEND && in.args[2] == 0)) &&
                                    core_freeze && literal.count(in.args[0]) != 0;
        const bool native_new = name == "new" && consts.count(in.args[0]) != 0 && native_value_class(consts[in.args[0]]);
        if (!frozen_literal && !native_new && (calls.count(name) == 0 || sh.defined.count(name) != 0)) return false;
        break;
      }
      default:
        return false;
    }
    if (!in.args.empty() && in.op != mrb::OP_SETCONST && in.op != mrb::OP_EXT1 && in.op != mrb::OP_EXT2 && in.op != mrb::OP_EXT3) {
      if (makes) literal.insert(in.args[0]);
      else literal.erase(in.args[0]);
      consts.erase(in.args[0]);
      if (in.op == mrb::OP_GETCONST) consts[in.args[0]] = sym_at(irep, in.args[1], in.pc);
    }
  }
  return true;
}

// DEF_ROM: the rows a later `private :name` (public, protected) of the same body changes take the visibility it gives in the
// run itself, when nothing runs between the def and the call (def_rom_inert) and the name has that one call. A run's rows
// then have up to two visibilities, which their order in the tables keeps (the first split rows, then the rest); the call
// finds the row with its visibility and changes nothing (mrbbc_visibility).
void def_rom_fold(Shared &sh) {
  std::map<std::pair<const mrb::Irep *, std::string>, int> calls;  // (body, name) -> its visibility calls
  for (const Shared::VisRomSite &v : sh.vis_rom_sites)
    for (const std::string &name : v.names) ++calls[{v.irep, name}];
  std::map<std::size_t, std::map<std::size_t, int>> rows_vis;  // site -> row -> visibility
  for (const Shared::VisRomSite &v : sh.vis_rom_sites) {
    for (const std::string &name : v.names) {
      if (calls[{v.irep, name}] != 1) continue;
      std::string item;
      if (g_no_sym_names) {
        item = name;
      } else {
        const auto sym = sh.symbols.find(name);
        if (sym == sh.symbols.end()) continue;
        item = sym->second;
      }
      long site = -1, row = -1;
      for (std::size_t i = 0; i < sh.def_rom_sites.size(); ++i) {
        const Shared::DefRomSite &d = sh.def_rom_sites[i];
        if (d.irep != v.irep || d.pc >= v.pc || (site >= 0 && sh.def_rom_sites[site].pc > d.pc)) continue;
        for (std::size_t k = 0; k < d.n; ++k) {
          if (sh.def_names[d.start + k] == item) {
            site = static_cast<long>(i);
            row = static_cast<long>(k);
          }
        }
      }
      if (site < 0 || !def_rom_inert(sh, *v.irep, sh.def_rom_sites[site].pc, v.pc)) continue;
      rows_vis[site][row] = v.visibility;
    }
  }
  for (auto &[i, vis] : rows_vis) {
    Shared::DefRomSite &d = sh.def_rom_sites[i];
    std::vector<int> final(d.n, d.vis);
    for (auto &[k, v] : vis) final[k] = v;
    std::set<int> kinds(final.begin(), final.end());
    if (kinds.size() > 2) continue;
    const int lo = final[0];
    const int hi = kinds.size() == 2 ? *std::find_if(final.begin(), final.end(), [&](int v) { return v != lo; }) : lo;
    // the rows of visibility lo first (a stable partition of the site's rows in the tables)
    std::vector<std::size_t> order;
    for (std::size_t k = 0; k < d.n; ++k)
      if (final[k] == lo) order.push_back(k);
    d.split = order.size();
    for (std::size_t k = 0; k < d.n; ++k)
      if (final[k] != lo) order.push_back(k);
    std::vector<std::string> names(d.n);
    std::string info(4 * d.n, '\0');
    for (std::size_t k = 0; k < d.n; ++k) {
      names[k] = sh.def_names[d.start + order[k]];
      info.replace(4 * k, 4, sh.def_info, 4 * (d.start + order[k]), 4);
    }
    for (std::size_t k = 0; k < d.n; ++k) sh.def_names[d.start + k] = names[k];
    sh.def_info.replace(4 * d.start, 4 * d.n, info);
    d.vis_lo = lo;
    d.vis_hi = hi;
    if (d.split == d.n) d.split = 0;
  }
}

// DEF_ROM's nodes: each site's run as a constant record, mrbrt.c's MRunRom (an MRun and its first row's index) behind the last
// 8 bytes of a GCHdr (its size, the kind GC_RUN, the flags marked and stack, a stuck count: neither the collector nor the
// counts write it). A node's next is the node of the site before it on its chain in boot order (boot_order), so a body run
// once on a new class links each of its nodes; a site whose names the chain has already (a redefinition) is its own next,
// which no list ever is, and mrbbc_def_rom defines it by its rows.
void def_rom_data(Shared &sh, const mrb::Irep &root, bool names_null) {
  const std::size_t n = sh.def_rom_sites.size();
  if (n == 0) return;
  std::multimap<std::pair<const mrb::Irep *, std::size_t>, std::size_t> at;
  for (std::size_t i = 0; i < n; ++i) at.emplace(std::make_pair(sh.def_rom_sites[i].irep, sh.def_rom_sites[i].pc), i);
  const std::vector<std::size_t> order = boot_order(root, n, at);
  const long P = g_pointer_bytes, rb = !names_null ? 4 : g_def_rows3 ? 3 : 6;
  const long size = (8 + 3 * P + 11 + 7) / 8 * 8;  // (the MRun, then its first row's index and the body's mode: MRunRom)
  // A node is a group of sites: a site and the ones after it in the same body on the same chain whose rows follow its rows
  // in the tables, with nothing between them that runs code (def_rom_inert), so the head's call defines the rows of all
  // and theirs find them there (mrbbc_def_rom_part); the rows' visibilities must fit a run's two ranges.
  struct Group {
    std::size_t head, last, n;
    std::vector<int> vis;  // the rows' visibilities in order
    std::string next;      // the node before it on its chain, or "" (or the node itself: a redefinition)
  };
  std::vector<Group> groups;
  std::vector<long> group_of(n, -1);
  std::vector<std::size_t> offset(n, 0);
  std::map<std::string, std::pair<long, std::set<std::string>>> chains;  // chain -> its open group and its names
  auto vis_of = [&](const Shared::DefRomSite &d) {
    std::vector<int> v(d.n, d.vis_hi);
    for (std::size_t k = 0; k < (d.split == 0 ? d.n : d.split); ++k) v[k] = d.vis_lo;
    return v;
  };
  auto two_ranges = [](const std::vector<int> &v) {
    std::size_t k = 0;
    while (k < v.size() && v[k] == v[0]) ++k;
    while (k < v.size() && v[k] == v.back()) ++k;
    return k == v.size();
  };
  for (std::size_t i : order) {
    const Shared::DefRomSite &site = sh.def_rom_sites[i];
    auto ch = chains.emplace(site.chain, std::make_pair(-1L, std::set<std::string>())).first;
    std::set<std::string> names;
    bool again = false;
    for (std::size_t k = site.start; k < site.start + site.n; ++k)
      again = again || ch->second.second.count(sh.def_names[k]) != 0 || !names.insert(sh.def_names[k]).second;
    const std::vector<int> v = vis_of(site);
    if (!again && ch->second.first >= 0 && site.vis != 3) {
      Group &g = groups[ch->second.first];
      const Shared::DefRomSite &last = sh.def_rom_sites[g.last];
      std::vector<int> both = g.vis;
      both.insert(both.end(), v.begin(), v.end());
      if (last.irep == site.irep && last.pc < site.pc && last.vis != 3 && site.start == last.start + last.n && two_ranges(both) &&
          def_rom_inert(sh, *site.irep, last.pc, site.pc)) {
        group_of[i] = ch->second.first;
        offset[i] = g.n;
        g.last = i;
        g.n += site.n;
        g.vis = both;
        ch->second.second.insert(names.begin(), names.end());
        continue;
      }
    }
    Group g{i, i, site.n, v, ""};
    if (again) g.next = "mrbbc_drom" + std::to_string(i);
    else if (ch->second.first >= 0) g.next = "mrbbc_drom" + std::to_string(groups[ch->second.first].head);
    group_of[i] = static_cast<long>(groups.size());
    groups.push_back(g);
    if (!again) {
      ch->second.first = group_of[i];
      ch->second.second.insert(names.begin(), names.end());
    }
  }
  for (const Group &g : groups) {
    const Shared::DefRomSite &site = sh.def_rom_sites[g.head];
    const std::string node = "mrbbc_drom" + std::to_string(g.head);
    std::size_t split = 0;
    while (split < g.vis.size() && g.vis[split] == g.vis[0]) ++split;
    if (split == g.vis.size()) split = 0;
    IrText o;
    o << "(global \"" << node << "\" (const (array " << size << " char)) " << size << " 8 (static) (init"
      << " (scalar 0 int (const int " << 3 * P + 8 << ")) (scalar 4 unsigned_char (const unsigned_char 19))"
      << " (scalar 5 unsigned_char (const unsigned_char 33)) (scalar 6 short (const short -512))";
    if (g.next.empty()) o << " (scalar 8 (ptr char) (null))";
    else o << " (addr 8 (ptr char) @\"" << g.next << "\" 8)";
    if (names_null) o << " (scalar " << 8 + P << " (ptr char) (null))";
    else o << " (addr " << 8 + P << " (ptr char) @\"mrbbc_defn\" " << static_cast<long>(site.start) * P << ")";
    o << " (addr " << 8 + 2 * P << " (ptr char) @\"mrbbc_defi\" " << static_cast<long>(site.start) * rb << ")"
      << " (scalar " << 8 + 3 * P << " int (const int " << g.n << "))"
      << " (scalar " << 8 + 3 * P + 4 << " short (const short " << split << "))"
      << " (scalar " << 8 + 3 * P + 6 << " unsigned_char (const unsigned_char " << g.vis.front() << "))"
      << " (scalar " << 8 + 3 * P + 7 << " unsigned_char (const unsigned_char " << g.vis.back() << "))"
      << " (scalar " << 8 + 3 * P + 8 << " short (const short " << static_cast<short>(site.start) << "))"
      << " (scalar " << 8 + 3 * P + 10 << " unsigned_char (const unsigned_char " << site.vis << "))))\n";
    sh.data << o.str();
  }
  // each site's group node and offset in place of its markers (def_rows_call)
  std::string &t = sh.functions;
  std::string out;
  out.reserve(t.size());
  std::size_t from = 0;
  // (the next marker of each kind at or after `from`, found by two searches for one byte: find_first_of tests every byte
  // of the text against both, which took more instructions than any pass before the lowering)
  std::size_t head_at = t.find('\002'), offset_at = t.find('\003');
  for (std::size_t m = std::min(head_at, offset_at); m != std::string::npos; m = std::min(head_at, offset_at)) {
    const std::size_t end = t.find(t[m], m + 1);
    const std::size_t i = std::stoul(t.substr(m + 1, end - m - 1));
    out.append(t, from, m - from);
    out += std::to_string(t[m] == '\002' ? groups[group_of[i]].head : offset[i]);
    from = end + 1;
    if (head_at < from) head_at = t.find('\002', from);
    if (offset_at < from) offset_at = t.find('\003', from);
  }
  out.append(t, from, std::string::npos);
  t = std::move(out);
}

void emit_name_items(Shared &sh, const std::string &name, const std::vector<std::string> &items) {
  if (items.empty()) return;
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  sh.data << "(global \"" << name << "\" (const (array " << items.size() << " (ptr char))) " << items.size() * pb
          << " " << pb << " (static) (init";
  for (std::size_t i = 0; i < items.size(); ++i) sh.data << " (addr " << i * pb << " (ptr char) @\"" << items[i] << "\" 0)";
  sh.data << "))\n";
}

// A static table of names (the mrbgem layers' tables, mrbbc_gem_tables): a constant array of the addresses of their
// strings, as def_table's. Its operand; empty for no names.
std::string gem_name_table(Shared &sh, const std::string &prefix, const std::vector<std::string> &names) {
  if (names.empty()) return "";
  const std::string item = prefix + std::to_string(sh.serial++);
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  IrText t;
  t << "(global \"" << item << "\" (const (array " << names.size() << " (ptr char))) " << names.size() * pb << " " << pb
    << " (static) (init";
  for (std::size_t i = 0; i < names.size(); ++i) t << " (addr " << i * pb << " (ptr char) @\"" << symbol_data(sh, names[i]) << "\" 0)";
  t << "))\n";
  sh.data << t.str();
  return "@\"" + item + "\"";
}

// A new inline-cache cell for an instance variable site (mrbbc_getiv_ic, mrbbc_setiv_ic): a zeroed static global of
// MRBBC_IVAR_IC_BYTES (48, 56 in the 16-byte layout) bytes, its operand returned.
// A new inline-cache cell for a send site (mrbbc_find_ic): a zeroed static global of MRBBC_SEND_IC_BYTES (64, 80 in the 16-byte layout) bytes.
std::string send_ic(Shared &sh) {
  std::string item = "mrbbc_sendic" + std::to_string(sh.ivar_ics++);
  const std::string bytes = g_value_bytes == 16 ? "80" : "64";
  sh.data << "(global \"" << item << "\" (array " << bytes << " char) " << bytes << " 8 (static)" << cache_cell_tls() << " (init (zero 0 " << bytes << ")))\n";
  return "@\"" + item + "\"";
}

// SEND_IC_INLINE: `id` (a new int) is mrbbc_find_ic's answer (finder 2, or 0) for recv at a site whose count is constant and that
// passes no keywords, its hit taken in place in a word layout with 8-byte pointers: the cell (SendIC, mrbrt.c) holds the
// method epoch's address, pending_alias_owner's, a flag that the cell's method sets no other pending value and was checked
// for this count, and its number. A hit is that flag, the epoch unchanged and the same receiver word; it clears the alias
// owner, as def_pending does. Anything else calls mrbbc_find_ic. --no-send-ic-inline calls it always.
void emit_find_ic(Ctx &c, const std::string &id, const std::string &recv, const std::string &name, const std::string &argc,
                  const std::string &kw, const std::string &ic, int finder = 2) {
  const std::string call = "(call int &\"" + sym_ns_fn("mrbbc_find_ic") + "\" (const int " + std::to_string(finder) + ") " +
                           recv + " " + name + " " + argc + " " + kw + " " + ic + ")";
  if (!g_send_ic_inline || !word_layout() || g_pointer_bytes != 8 || argc.rfind("(const ", 0) != 0 || kw != "(const long 0)") {
    c.line("(let " + id + " int " + call + ")");
    return;
  }
  const long P = 8, W = g_value_bytes;
  // SendIC's fields (mrbrt.c, which checks these offsets): eptr, aptr, fast and fid, argc1 and kw, cls, def, epoch, recv
  const long fast_off = 2 * P, fid_off = 2 * P + 4, epoch_off = 2 * P + 16 + 2 * P, recv_off = (epoch_off + 8 + W - 1) / W * W;
  const std::string w = wty();
  const std::string done = done_label(c), fp = c.fresh(), f = c.fresh(), nz = c.fresh();
  c.line("(let " + id + " int (const int -1))");
  c.line("(let " + fp + " (ptr int) (offset " + ic + " " + std::to_string(fast_off) + "))");
  c.line("(let " + f + " int (load int " + fp + "))");
  c.line("(let " + nz + " bool (ne int " + f + " (const int 0)))");
  c.line("(if " + nz + " (then");
  const std::string epp = c.fresh(), cur = c.fresh(), sp = c.fresh(), snap = c.fresh(), now = c.fresh();
  std::string ep = c.fresh();
  if (g_rt_direct) {
    ep = "@\"mrbbc_rt_meth_epoch\"";
  } else {
    c.line("  (let " + epp + " (ptr (ptr long)) (offset " + ic + " 0))");
    c.line("  (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  }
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
  const std::string app = c.fresh(), ip = c.fresh(), iv = c.fresh();
  std::string ap = c.fresh();
  if (g_rt_direct) {
    ap = "@\"mrbbc_rt_alias_owner\"";
  } else {
    c.line("      (let " + app + " (ptr (ptr long)) (offset " + ic + " " + std::to_string(P) + "))");
    c.line("      (let " + ap + " (ptr long) (load (ptr long) " + app + "))");
  }
  c.line("      (store long " + ap + " (const long 0))");
  c.line("      (let " + ip + " (ptr int) (offset " + ic + " " + std::to_string(fid_off) + "))");
  c.line("      (let " + iv + " int (load int " + ip + "))");
  c.line("      (set " + id + " " + iv + ")");
  c.line("      (goto " + done + ")))))))");
  const std::string r = c.fresh();
  c.line("(let " + r + " int " + call + ")");
  c.line("(set " + id + " " + r + ")");
  c.line("(label " + done + ")");
}


std::string ivar_ic(Shared &sh) {
  std::string item = "mrbbc_ivic" + std::to_string(sh.ivar_ics++);
  const char *bytes = g_value_bytes == 16 ? "56" : "48";
  sh.data << "(global \"" << item << "\" (array " << bytes << " char) " << bytes << " 8 (static)" << cache_cell_tls() << " (init (zero 0 " << bytes << ")))\n";
  return "@\"" + item + "\"";
}

// ACCESSOR_CELL (--no-accessor-cell): the cell of an inlined accessor's site. Where the cells are a thread's own
// (--thread-state) every site of one accessor has the same cell: a send that several classes' readers can answer is a
// chain of tests with a site for each, so a program has many times more of these sites than of sends (nfld: 39 000 of
// its 46 000 cells), and a new thread's state, which the C library clears at its start, was mostly these cells (2.2 of
// 3.3 MB). A cell answers for itself whatever site filled it (the object, the epoch, the class's slot), so what the
// sites share is only which object's read is the shortest.
bool g_accessor_cell = true;
std::string accessor_ic(Shared &sh, int m) {
  if (!g_accessor_cell || !g_thread_state) return ivar_ic(sh);
  const auto at = sh.accessor_cells.find(m);
  if (at != sh.accessor_cells.end()) return at->second;
  return sh.accessor_cells.emplace(m, ivar_ic(sh)).first->second;
}

// The epoch half of an ivar cell's hit (emit_getiv, emit_setiv), inside the branch of self's match: now is true when the
// cell's epoch (snap) is the runtime's. RT_DIRECT reads the epoch itself (mrbbc_rt_ivar_epoch, never 0, so a zeroed cell
// fails here); otherwise a zero snap (an empty cell, whose epoch pointer is null) is tested first, in a branch of its own
// that the caller closes ("))" more).
void emit_ivar_epoch_check(Ctx &c, const std::string &ic, long epoch_off, long eptr_off, std::string &snap, std::string &now) {
  const std::string sp = c.fresh(), cur = c.fresh();
  snap = c.fresh();
  now = c.fresh();
  c.line("  (let " + sp + " (ptr long) (offset " + ic + " " + std::to_string(epoch_off) + "))");
  c.line("  (let " + snap + " long (load long " + sp + "))");
  if (g_rt_direct) {
    c.line("    (let " + cur + " long (load long @\"mrbbc_rt_ivar_epoch\"))");
    c.line("    (let " + now + " bool (eq long " + cur + " " + snap + "))");
    return;
  }
  const std::string nz = c.fresh(), epp = c.fresh(), ep = c.fresh();
  c.line("  (let " + nz + " bool (ne long " + snap + " (const long 0)))");
  c.line("  (if " + nz + " (then");
  c.line("    (let " + epp + " (ptr (ptr long)) (offset " + ic + " " + std::to_string(eptr_off) + "))");
  c.line("    (let " + ep + " (ptr long) (load (ptr long) " + epp + "))");
  c.line("    (let " + cur + " long (load long " + ep + "))");
  c.line("    (let " + now + " bool (eq long " + cur + " " + snap + "))");
}

// GETIV at a site with the inline-cache cell ic (mrbbc_getiv_ic). In the word layouts the cell's hit is read here: self's
// word at offset 0, a nonzero epoch equal to the runtime's (through the pointer the cell keeps), and the value is the word the
// cell's node points to (an unboxed Float's double 8 bytes past it); the offsets are the runtime's IvarIC and IvSlot (mrbrt.c
// checks them). Anything else, and the 16-byte layout, calls.
// give: the reader is a Float operator (lower_irep's getiv_site, fret_site): an instance variable that holds an unboxed
// Float (MRBBC_W_FLTIV, "Floats across calls") gives its double (mrbbc_fret_give) and leaves dst. Otherwise such a node is
// read by the runtime's path, which boxes the Float into the node first.
void emit_getiv(Ctx &c, const std::string &ic, const std::string &dst, const std::string &self, const std::string &sym,
                bool give = false) {
  const std::string call = "(eval (call void &\"" +
                           sym_ns_fn(give && flt_inline() ? "mrbbc_getiv_ic_give" : "mrbbc_getiv_ic") + "\" " + dst + " " +
                           self + " " + sym + " " + ic + "))";
  if (!word_layout() || (g_compact && !give)) {
    c.line(call);
    return;
  }
  const long P = g_pointer_bytes, W = g_value_bytes;
  const long node_off = (W + P - 1) / P * P, epoch_off = node_off + P, eptr_off = node_off + 2 * P, val_off = 0;
  const std::string w = wty();
  const std::string sw = load_word(c, self);
  // a hit jumps past the call (no flag to set and test again)
  const std::string done = done_label(c);
  std::string cp = c.fresh(), cw = c.fresh(), same = c.fresh();
  c.line("(let " + cp + " (ptr " + w + ") (offset " + ic + " 0))");
  c.line("(let " + cw + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + same + " bool (eq " + w + " " + sw + " " + cw + "))");
  c.line("(if " + same + " (then");
  std::string snap, now;
  emit_ivar_epoch_check(c, ic, epoch_off, eptr_off, snap, now);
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
      c.line("      (if " + isf + " (then (let " + fp + " (ptr double) (offset " + node + " 8))");
      c.line("        (let " + fd + " double (load double " + fp + ")) " + fret_give_ir(fd));
      c.line("        (goto " + done + ")))");
    }
    c.line("      (if " + isf + " (then) (else");
  }
  c.line("      (let " + dp + " (ptr " + w + ") (offset " + dst + " 0))");
  c.line("      " + rc_count(v) + "(store " + w + " " + dp + " " + v + ")");
  c.line("      (goto " + done + ")" + std::string(flt_inline() ? "))" : "") + ")))" + (g_rt_direct ? "" : "))") + ")");
  c.line(call);
  c.line("(label " + done + ")");
}

// SETIV at a site with the inline-cache cell ic (mrbbc_setiv_ic). In the word layouts the cell's hit is written here, as
// emit_getiv reads one: self's word at offset 0 and a nonzero epoch equal to the runtime's, and the value's word is stored in
// the node's val. A hit needs no check that self is still mutable: only mrbbc_setiv_ic fills a SETIV site's cell, after its
// check, and the runtime bumps the epoch when it freezes an object that has instance variables (freeze_object). Anything
// else, and the 16-byte layout, calls.
void emit_setiv(Ctx &c, const std::string &ic, const std::string &self, const std::string &sym, const std::string &val) {
  const std::string call = "(eval (call void &\"" + sym_ns_fn("mrbbc_setiv_ic") + "\" " + self + " " + sym + " " + val + " " + ic + "))";
  if (!word_layout() || (g_compact)) {
    c.line(call);
    return;
  }
  const long P = g_pointer_bytes, W = g_value_bytes;
  const long node_off = (W + P - 1) / P * P, epoch_off = node_off + P, eptr_off = node_off + 2 * P, val_off = 0;
  const std::string w = wty();
  const std::string sw = load_word(c, self);
  const std::string done = done_label(c);
  std::string cp = c.fresh(), cw = c.fresh(), same = c.fresh();
  c.line("(let " + cp + " (ptr " + w + ") (offset " + ic + " 0))");
  c.line("(let " + cw + " " + w + " (load " + w + " " + cp + "))");
  c.line("(let " + same + " bool (eq " + w + " " + sw + " " + cw + "))");
  c.line("(if " + same + " (then");
  std::string snap, now;
  emit_ivar_epoch_check(c, ic, epoch_off, eptr_off, snap, now);
  c.line("    (if " + now + " (then");
  const std::string vw = load_word(c, val);
  std::string np = c.fresh(), node = c.fresh(), vp = c.fresh();
  c.line("      (let " + np + " (ptr (ptr unsigned_char)) (offset " + ic + " " + std::to_string(node_off) + "))");
  c.line("      (let " + node + " (ptr unsigned_char) (load (ptr unsigned_char) " + np + "))");
  c.line("      (let " + vp + " (ptr " + w + ") (offset " + node + " " + std::to_string(val_off) + "))");
  // (counting: the node's old value is released, as mrbbc_setiv_ic's store does)
  if (g_rc_heap && g_value_bytes != 16)
    c.line("      (eval (call void &\"mrbbc_rc_inc_word\" " + vw + ")) (eval (call void &\"mrbbc_rc_store_word\" " + vp + " " + vw + "))");
  else c.line("      (store " + w + " " + vp + " " + vw + ")");
  c.line("      (goto " + done + ")))" + (g_rt_direct ? "" : "))") + "))");
  c.line(call);
  c.line("(label " + done + ")");
}

// A symbol that prints as :NAME with no quotes: an identifier, optionally ending in ?, ! or =.
bool plain_symbol(const std::string &s) {
  auto alpha = [](char ch) {  // (a non-ASCII byte is part of an identifier, as in CRuby)
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || static_cast<unsigned char>(ch) >= 0x80;
  };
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
#include "../../tests/mrbbc/runtime/mrbbc_core_shapes.inc"
#include "../../tests/mrbbc/runtime/mrbbc_object_names.inc"
#include "../../tests/mrbbc/runtime/mrbbc_runtime_names.inc"

// The Kernel methods CRuby defines on every object (its public and private module functions). A self call of one of these
// names that the closed program does not define is still a call of Kernel's method: it stays a refusal rather than a
// NoMethodError at run time.
bool kernel_method_name(const std::string &name) {
  static const char *const names[] = {
      "Array", "Complex", "Float", "Hash", "Integer", "Rational", "String", "__callee__", "__dir__", "__method__", "abort",
      "at_exit", "autoload", "autoload?", "binding", "block_given?", "caller", "caller_locations", "catch", "eval", "exit",
      "exit!", "fail", "fork", "format", "gets", "global_variables", "iterator?", "lambda", "load", "local_variables", "loop", "open",
      "p", "pp", "print", "printf", "proc", "putc", "puts", "raise", "rand", "readline", "readlines", "require",
      "require_relative", "select", "set_trace_func", "sleep", "spawn", "sprintf", "srand", "syscall", "system", "test",
      "throw", "trace_var", "trap", "untrace_var", "warn"};
  for (const char *n : names) {
    if (name == n) return true;
  }
  return false;
}

// The functions of Kernel and methods of Object that a self call reaches as builtins when self's class has no method of the name, though
// another class of the program has one (KernelFallback). The others test it where they are lowered (self_dispatch_open).
bool kernel_fallback_name(const std::string &name) {
  static const std::set<std::string> names = {
      "Array", "Complex", "Float", "Hash", "Integer", "Rational", "abort", "at_exit", "block_given?", "catch",
      "exec", "exit", "exit!", "fork", "lambda", "loop", "putc", "rand", "sleep", "spawn", "srand", "system", "throw", "trap",
      "instance_variable_get", "instance_variable_set", "instance_variable_defined?", "instance_variables", "itself", "tap", "then",
      // Module's, in a class method
      "const_get", "const_defined?", "const_set", "constants", "ancestors", "superclass", "method_defined?", "instance_method",
      "instance_methods", "class_variable_get", "class_variable_set", "class_variable_defined?", "remove_const"};
  return names.count(name) != 0;
}

// a method every plain object answers (Object's, Kernel's and BasicObject's: mrbbc_object_names), which method_missing never sees
bool mruby_object_method_name(const std::string &name) {
  return std::binary_search(std::begin(mrbbc_object_names), std::end(mrbbc_object_names), name.c_str(),
                            [](const char *x, const char *y) { return std::strcmp(x, y) < 0; });
}

// what BasicObject itself answers (the instances of a class whose superclass is BasicObject have these and no other Object method)
bool basic_object_method_name(const std::string &name) {
  static const char *const names[] = {"!", "!=", "==", "__id__", "__send__", "equal?", "initialize", "instance_eval",
                                      "instance_exec", "method_missing", "singleton_method_added",
                                      "singleton_method_removed", "singleton_method_undefined"};
  for (const char *n : names) {
    if (name == n) return true;
  }
  return false;
}

bool mruby_builtin_name(const std::string &name) {
  return std::binary_search(std::begin(mrbbc_builtin_names), std::end(mrbbc_builtin_names), name.c_str(),
                            [](const char *x, const char *y) { return std::strcmp(x, y) < 0; });
}

// Whether a core class of CRuby has a public instance method of the name, one that mruby lacks included (Regexp#source)
bool core_method_name(const std::string &name) {
  static const std::set<std::string> names = [] {
    std::set<std::string> all;
    for (const auto &cls : core_shapes) {
      for (const char *const *p = cls.shapes; *p != nullptr; p += 2) all.insert(p[0]);
    }
    return all;
  }();
  return mruby_builtin_name(name) || names.count(name) != 0;
}

// Whether a run-time accessor (Shared::dyn_reader, dyn_writer) may answer a call of name with n arguments, k keyword pairs and
// has_blk: a reader of no arguments, or a writer (name=) of one, and no keywords or block. A builtin name of mruby is not
// taken: a call of one that the lowering does not run stays refused (it is more likely the builtin than an accessor).
// Whether a call of a name the program defines nowhere may be a method that a define_method of a name known only at run time made
// (Shared::dm_dynamic): it is looked up on the receiver at run time, as the lowered calls of such names are (lower_send's
// dispatch), whatever its arguments (keywords, splat) and block, and not a builtin's name.
bool dyn_dm_call(const Shared &sh, const std::string &name, unsigned, unsigned, bool) {
  return (sh.dm_dynamic || sh.singleton_alias_dyn) && !mruby_builtin_name(name);
}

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

// The same for an explicit send with a block or keywords, which lower_send forwards to it (mrbbc_method_missing_kw).
// A splat's too (`config.name(...)`), whose arguments the call has as a vector.
bool method_missing_forwards(const Shared &sh, unsigned) { return sh.defined.count("method_missing") != 0; }

// A global variable the runtime keeps for the program ($name, with a plain identifier after the $): not one of the special
// globals of mruby ($_, $DEBUG, $VERBOSE, ...) or the host's ($stdin, $stdout, $stderr, $0, $PROGRAM_NAME).
// $-w is $VERBOSE and $> is $stdout (CRuby's other names of them).
std::map<std::string, std::string> g_gvar_aliases;  // `alias $new $old` of the whole program (kGvarAlias): new to old
const char *const kGvarAlias = "__mrbbc_alias_gvar__";  // the marker call mrbc_rb emits for one
std::string canonical_global(const std::string &s) {
  const auto it = g_gvar_aliases.find(s);
  const std::string &n = it == g_gvar_aliases.end() ? s : it->second;
  return n == "$-w" ? "$VERBOSE" : n == "$>" ? "$stdout" : n;
}

// $1, $2, ... $13: the capture's number, or -10 (no numbered reference).
int numbered_group(const std::string &s) {
  if (s.size() < 2 || s.size() > 6 || s[0] != '$' || s[1] < '1' || s[1] > '9') return -10;
  for (std::size_t i = 2; i < s.size(); ++i)
    if (s[i] < '0' || s[i] > '9') return -10;
  return std::stoi(s.substr(1));
}

bool plain_global(const std::string &s) {
  static const char *const reserved[] = {"_", "DEBUG", "VERBOSE", "LOAD_PATH", "LOADED_FEATURES", "FILENAME",
                                         "PROGRAM_NAME", "stdin", "stdout", "stderr"};
  auto alpha = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; };
  auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
  if (s.size() < 2 || s[0] != '$' || !alpha(s[1])) return false;
  for (std::size_t i = 2; i < s.size(); ++i) {
    if (!alpha(s[i]) && !digit(s[i])) return false;
  }
  // an XP/VX game reads $DEBUG as the flag its host sets for test play: a module's is the program's like any other
  if (g_module_mode && s == "$DEBUG") return true;
  for (const char *r : reserved) {
    if (s.substr(1) == r) return false;
  }
  return true;
}

// The name of an operator method that a def may give (`def +(o)`): it prints as :+ with no quotes, as mruby's inspect does.
bool operator_symbol(const std::string &s) {
  static const char *const names[] = {"+",  "-",  "*",  "/",  "%",  "**", "==", "!=", "<",  "<=", ">", ">=", "<=>", "===",
                                      "!",  "~",  "&",  "|",  "^",  ">>", "<<", "[]", "[]=", "+@", "-@", "=~", "!~"};
  for (const char *n : names) {
    if (s == n) return true;
  }
  return false;
}

// A method name and the code a runtime entry takes for it.
struct NameCode {
  const char *name;
  int code;
};
// The code of NAME in TABLE (the first row of the name); false, and CODE as it was, for a name that is not there.
template <std::size_t N>
bool name_code(const NameCode (&table)[N], const std::string &name, int &code) {
  for (const NameCode &row : table) {
    if (name == row.name) {
      code = row.code;
      return true;
    }
  }
  return false;
}

// The method of a SEND0 (no argument) the runtime implements, by its name (enum mrbbc_method); false for any other.
bool zero_arg_method(const std::string &name, int &code) {
  static const NameCode kCodes[] = {
      {"__to_int", kMToInt}, {"__svalue", kMSvalue}, {"path", kMPath}, {"hash", kMHash}, {"to_s", kMToS}, {"size", kMSize},
      {"bytesize", kMBytesize}, {"b", kMBinary}, {"begin", kMRangeBegin}, {"end", kMRangeEnd},
      {"exclude_end?", kMRangeExclude}, {"max", kMMax}, {"length", kMLength}, {"!", kMNot}, {"inspect", kMInspect},
      {"first", kMFirst}, {"last", kMLast}, {"reverse", kMReverse}, {"join", kMJoin}, {"message", kMMessage},
      {"name", kMName}, {"superclass", kMSuperclass}, {"class", kMClass}, {"frozen?", kMFrozen}, {"freeze", kMFreeze},
      {"dup", kMDup}, {"clone", kMClone}, {"nil?", kMNilP}, {"empty?", kMEmptyP}, {"to_sym", kMToSym}, {"intern", kMIntern}, {"to_str", kMToStr},
      {"to_i", kMToI}, {"ord", kMOrd}, {"object_id", kMObjectId}, {"__id__", kMObjectId}, {"source", kMSource},
      {"captures", kMCaptures}, {"pre_match", kMPreMatch}, {"post_match", kMPostMatch}, {"abs", kMAbs},
      {"positive?", kMPositiveP}, {"negative?", kMNegativeP}, {"nonzero?", kMNonzeroP}, {"to_a", kMToA}, {"entries", kMToA},
      {"valid_encoding?", kMValidEncoding}, {"ascii_only?", kMAsciiOnly}, {"succ", kMSucc}, {"next", kMNext},
      {"id2name", kMId2name}, {"encoding", kMEncoding}, {"~", kMInvert}, {"zero?", kMZeroP}, {"to_f", kMToF},
      {"infinite?", kMInfiniteP}, {"-@", kMUminus}, {"nan?", kMNanP}, {"truncate", kMTruncate}, {"clear", kMClear},
      {"shift", kMShift}, {"keys", kMKeys}, {"values", kMValues}, {"sort", kMSort}, {"tally", kMTally}, {"uniq", kMUniq},
      {"even?", kMEvenP}, {"odd?", kMOddP}, {"pop", kMPop}, {"chr", kMChr}, {"min", kMMin},
      {"minmax", kMMinmax},  // Array#minmax with no block: [min, max]
      {"flatten", kMFlatten}, {"compact", kMCompact}, {"chars", kMChars}, {"bytes", kMBytes}, {"+@", kMUplus},
      {"count", kMCount},
      {"current", kMCurrent},  // Thread.current
      {"stat", kMStat},  // GC.stat
      {"start", kMStart},  // GC.start
      {"each_index", kMEachIndex},  // without a block: the Array of the indices
      {"bit_length", kMBitLength},
      {"split", kMSplit},  // no argument: awk-style, as split(" ")
      {"ancestors", kMAncestors},  // Module#ancestors (with the modules a class includes)
      {"invert", kMHashInvert},  // Hash#invert
      {"uniq!", kMUniqBang},
      // the parts of a Complex (and Numeric's of an Integer or a Float)
      {"real", kMReal}, {"imaginary", kMImag}, {"imag", kMImag}, {"conjugate", kMConj}, {"conj", kMConj}, {"arg", kMArg},
      {"angle", kMArg}, {"phase", kMArg}, {"abs2", kMAbs2}, {"rectangular", kMRect}, {"rect", kMRect}, {"polar", kMPolar},
      {"real?", kMRealP}, {"compare_by_identity", kMCompareByIdentity},
      {"sum", kMSum},  // String#sum (16 bits) and Array#sum of Integers
      {"__times_ary", kMTimesAry},  // a blockless Integer#times a map, each, ... consumes (OP_SEND0)
      {"to_r", kMToR}, {"numerator", kMNumerator}, {"denominator", kMDenominator}, {"singleton_class?", kMSingletonClassP},
      {"peek", kMPeek},  // Enumerator#peek (to_enum's object)
      {"rewind", kMRewind},  // Enumerator#rewind
      {"each", kMEach},  // each without a block: the Enumerator (an Array stands for it)
  };
  return name_code(kCodes, name, code);
}

// The one-argument String (and Array) builtins of a SEND (mrbbc_str_one, by its code): include?, delete_prefix,
// delete_suffix and their bang forms, partition, rpartition, casecmp, casecmp?, equal? and getbyte. False for any other
// name.
bool str1_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"include?", kStrInclude}, {"delete_prefix", kStrDelPrefix}, {"delete_suffix", kStrDelSuffix},
      {"partition", kStrPartition}, {"rpartition", kStrRpartition}, {"casecmp", kStrCasecmp}, {"casecmp?", kStrCasecmpP},
      {"equal?", kStrEqual}, {"getbyte", kStrGetbyte}, {"delete_prefix!", kStrDelPrefixBang},
      {"delete_suffix!", kStrDelSuffixBang}, {"anybits?", kStrAnybits}, {"allbits?", kStrAllbits}, {"nobits?", kStrNobits},
      {"force_encoding", kStrForceEncoding}, {"encode", kStrEncode}, {"encode!", kStrEncodeBang},
  };
  return name_code(kCodes, name, which);
}

// The chomp-family methods (mrbbc_str_chomp, by its code): chomp, chomp!, chop and chop!. False for any other name.
bool str_chomp_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"chomp", kStrChomp}, {"chomp!", kStrChompBang}, {"chop", kStrChop}, {"chop!", kStrChopBang},
  };
  return name_code(kCodes, name, which);
}

// The mutating String builtins of no argument (mrbbc_str_mut, by its code): strip, lstrip, rstrip and the case mappings
// downcase, upcase, capitalize and swapcase, each with its bang form. False for any other name.
bool str_mut_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"strip", kStrStrip}, {"lstrip", kStrLstrip}, {"rstrip", kStrRstrip}, {"strip!", kStrStripBang},
      {"lstrip!", kStrLstripBang}, {"rstrip!", kStrRstripBang}, {"downcase", kStrDowncase}, {"upcase", kStrUpcase},
      {"capitalize", kStrCapitalize}, {"swapcase", kStrSwapcase}, {"downcase!", kStrDowncaseBang},
      {"upcase!", kStrUpcaseBang}, {"capitalize!", kStrCapitalizeBang}, {"swapcase!", kStrSwapcaseBang},
  };
  return name_code(kCodes, name, which);
}

// The metaprogramming declarations of a self call in the main program or a class body (mrbbc_metadef, by its code):
// alias_method (exactly two arguments), module_function (any number) and private_class_method (at least one). False for
// any other name.
bool metadef_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"alias_method", kMetaAlias}, {"module_function", kMetaModuleFunc}, {"private_class_method", kMetaPrivateClass},
      {"remove_method", kMetaRemove}, {"undef_method", kMetaUndef},
  };
  return name_code(kCodes, name, which);
}

// The Module methods of a class or module value and of a singleton class value (mrbbc_mod_op, by its code) that a call with an
// explicit receiver (or a self call of singleton_class?) lowers, with n arguments: singleton_class?, attr_reader, attr_writer
// and attr_accessor of names, alias_method of two, remove_method and undef_method of names, private, public and protected of
// names. False for any other name or count.
constexpr int kMoSingletonP = 0, kMoAttrReader = 1, kMoAttrWriter = 2, kMoAttrAccessor = 3, kMoAlias = 4, kMoRemove = 5,
              kMoUndef = 6, kMoPrivate = 7, kMoPublic = 8, kMoProtected = 9;
bool mod_op_method(const std::string &name, unsigned n, int &op) {
  if (n == 15) return false;
  static const NameCode kCodes[] = {
      {"singleton_class?", kMoSingletonP}, {"attr_reader", kMoAttrReader}, {"attr_writer", kMoAttrWriter},
      {"attr_accessor", kMoAttrAccessor}, {"alias_method", kMoAlias}, {"remove_method", kMoRemove},
      {"undef_method", kMoUndef}, {"private", kMoPrivate}, {"public", kMoPublic}, {"protected", kMoProtected},
  };
  if (!name_code(kCodes, name, op)) return false;
  if (op == kMoSingletonP) return n == 0;
  if (op == kMoAlias) return n == 2;
  return n >= 1;
}

// The Module methods that the runtime's module_op_call runs for a class or module on which the lookup found no method of the name.
bool module_op_name(const std::string &name) {
  return name == "alias_method" || name == "remove_method" || name == "undef_method" || name == "private" || name == "public" ||
         name == "protected";
}

// byteslice, index, rindex and find_index (mrbbc_str_idx, by its code), one or two arguments. False for any other name.
bool str_idx_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"byteslice", kStrByteslice}, {"index", kStrIndex}, {"rindex", kStrRindex}, {"find_index", kStrFindIndex},
  };
  return name_code(kCodes, name, which);
}

// center, ljust and rjust (mrbbc_str_justify, by its code), one or two arguments. False for any other name.
bool str_just_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"center", kStrCenter}, {"ljust", kStrLjust}, {"rjust", kStrRjust},
  };
  return name_code(kCodes, name, which);
}

// The one-argument reflection builtins of a class or module (mrbbc_mod_query, by its code): method_defined? and
// const_defined? (one or two arguments for the latter). False for any other name.
bool mod_query_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"method_defined?", kModMethodDefined}, {"const_defined?", kModConstDefined},
      {"private_method_defined?", kModPrivateMethodDefined}, {"protected_method_defined?", kModProtectedMethodDefined},
      {"public_method_defined?", kModPublicMethodDefined},
  };
  return name_code(kCodes, name, which);
}

// The reflection method of a SEND with one argument (is_a?, kind_of?, respond_to?, instance_of?); false for any other name.
bool reflection_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"is_a?", kRIsA}, {"kind_of?", kRIsA}, {"respond_to?", kRRespondTo}, {"instance_of?", kRInstanceOf},
  };
  return name_code(kCodes, name, which);
}

// The method of a SEND with one argument that mrbbc_regex_send runs (=~, ===, match? and match); false for any other name.
bool regex_method(const std::string &name, int &which) {
  static const NameCode kCodes[] = {
      {"=~", kRxMatchOp}, {"===", kRxEqq},
      {"__case_eqq", kRxSplatEqq},  // `when *list` and `rescue *list`
      {"match?", kRxMatchP}, {"match", kRxMatch},
  };
  return name_code(kCodes, name, which);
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
  static const NameCode kCodes[] = {
      {"+", kOpAdd}, {"-", kOpSub}, {"*", kOpMul}, {"/", kOpDiv}, {"==", kOpEq}, {"!=", kOpNeq}, {"<", kOpLt}, {"<=", kOpLe},
      {">", kOpGt}, {">=", kOpGe}, {"**", kOpPow}, {"%", kOpMod}, {"&", kOpAnd}, {"|", kOpOr}, {"^", kOpXor}, {"<=>", kOpCmp},
      {">>", kOpShr},
  };
  return name_code(kCodes, name, op);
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
    return name == "eql?" || name == "localtime" || name == "getlocal" || name == "iso8601" || name == "xmlschema" || name == "strftime";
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
      {"include?", 1, 1}, {"fetch", 1, 2},     {"delete", 1, 1}, {"ancestors", 0, 0}, {"truncate", 0, 1}};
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
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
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

// Whether a body has a `**nil` parameter: mrbc_rb --mruby41 makes it a `**` parameter whose Hash must be empty, a KEYEND with no
// named keyword (one with names and a `**` has no KEYEND).
bool nokey_body(const mrb::Irep &body) {
  Params p;
  if (!body_params(body, p) || !p.kdict) return false;
  for (const mrb::Insn &in : decode_lowered(body)) {
    if (in.op == mrb::OP_KEYEND) return true;
  }
  return false;
}

// The KARGs of a method's named keywords, in the order declared: each names its keyword and the local that holds its value.
std::vector<mrb::Insn> named_keywords(const mrb::Irep &method) {
  std::vector<mrb::Insn> out;
  for (const mrb::Insn &in : decode_lowered(method)) {
    if (in.op == mrb::OP_KARG) out.push_back(in);
  }
  return out;
}

// REQ_KW: the required keywords of a body, in the order declared: the KARGs whose key no KEY_P tests first (an optional
// keyword is KEY_P, its default, then KARG).
std::vector<std::string> required_keywords(const mrb::Irep &body) {
  std::vector<std::string> req;
  std::set<std::string> optional;
  for (const mrb::Insn &in : decode_lowered(body)) {
    if (in.op != mrb::OP_KEY_P && in.op != mrb::OP_KARG) continue;
    const std::string &name = sym_at(body, in.args[1], in.pc);
    if (in.op == mrb::OP_KEY_P) optional.insert(name);
    else if (optional.count(name) == 0) req.push_back(name);
  }
  return req;
}

// REQ_KW: the program's bodies with required keywords, for the runtime's argument errors (mrbbc_reqkw): "KEY:a,b;" for each,
// KEY twice the method's number, or twice the block's plus one. Empty when no body has one: such a program carries nothing.
std::string reqkw_table(const Shared &sh) {
  std::string t;
  for (int blocks = 0; blocks < 2; ++blocks) {
    std::map<int, const mrb::Irep *> by_id;
    for (const auto &e : blocks != 0 ? sh.block_ids : sh.method_ids) by_id[e.second] = e.first;
    for (const auto &e : by_id) {
      if (sh.pruned.count(e.second) != 0) continue;
      const std::vector<std::string> req = required_keywords(*e.second);
      if (req.empty()) continue;
      t += std::to_string(2 * e.first + blocks) + ":";
      for (std::size_t i = 0; i < req.size(); ++i) t += (i != 0 ? "," : "") + req[i];
      t += ";";
    }
  }
  return t;
}

// arity_takes: whether a method body takes exactly n positional arguments with no keywords (the lookup's arity check passes):
// the required and optional counts, and no rest only when n is within them. A body with other parameters is not bound.
bool arity_takes(const mrb::Irep &body, long n) {
  Params p;
  if (!body_params(body, p)) return false;
  if (p.post != 0 || p.blk || p.noblock) return false;
  if ((p.kd != 0 || p.kdict) && !required_keywords(body).empty()) return false;
  if (n < p.req) return false;
  if (p.rest == 0 && n > p.req + p.opt) return false;
  return true;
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
  const auto &insns = decode_lowered(body);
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
    } else if (cond_jump(in.op)) {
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
  const std::vector<mrb::Insn> &insns = decode_lowered(body);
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
    const std::size_t nops = cond_jump(in.op) ? 1 : in.args.size();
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

// Whether a body has only required parameters, the case vm.c's ENTER takes on its fast path. A `&nil` parameter is not on
// that path (its bit is outside the fast path's mask).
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

// g_gvar_aliases of every marker in the program, chains followed; a name aliased to two globals is refused.
void collect_gvar_aliases(const mrb::Irep &root) {
  g_gvar_aliases.clear();
  std::map<std::string, std::string> direct;
  std::vector<const mrb::Irep *> todo{&root};
  while (!todo.empty()) {
    const mrb::Irep *irep = todo.back();
    todo.pop_back();
    for (std::size_t r = 0; r < irep->reps.size(); ++r) todo.push_back(&irep->reps[r]);
    std::vector<mrb::Insn> insns = decode_lowered(*irep);
    // (a symbol past the first 256 of the program has its load widened by an EXT instruction)
    insns.erase(std::remove_if(insns.begin(), insns.end(),
                               [](const mrb::Insn &in) { return in.op == mrb::OP_EXT1 || in.op == mrb::OP_EXT2 || in.op == mrb::OP_EXT3; }),
                insns.end());
    for (std::size_t i = 2; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_SSEND || in.args[2] != 2 || sym_at(*irep, in.args[1], in.pc) != kGvarAlias) continue;
      if (insns[i - 2].op != mrb::OP_LOADSYM || insns[i - 1].op != mrb::OP_LOADSYM)
        throw std::runtime_error("malformed: the names of a global variable's alias at pc " + std::to_string(in.pc));
      const std::string name = sym_at(*irep, insns[i - 2].args[1], insns[i - 2].pc);
      const std::string old = sym_at(*irep, insns[i - 1].args[1], insns[i - 1].pc);
      const auto put = direct.emplace(name, old);
      if (!put.second && put.first->second != old) throw Refused("refused: " + name + " is aliased to two global variables");
    }
  }
  for (const auto &a : direct) {
    std::string old = a.second;
    std::set<std::string> seen{a.first};
    for (auto it = direct.find(old); it != direct.end(); it = direct.find(old)) {
      if (!seen.insert(old).second) throw Refused("refused: global variables aliased in a cycle (" + a.first + ")");
      old = it->second;
    }
    g_gvar_aliases[a.first] = old;
  }
}

// The child irep an operand names (a TDEF's body or a BLOCK's), checked against the irep.
// Whether an instruction of body, or of any block nested in it, satisfies pred (the children of a body are its reps).
bool subtree_has(const mrb::Irep &body, bool (*pred)(const mrb::Insn &)) {
  for (const mrb::Insn &in : decode_lowered(body)) {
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

// root and every irep below it: a parent before its children, a later child's subtree before an earlier child's.
std::vector<const mrb::Irep *> irep_tree(const mrb::Irep &root) {
  std::vector<const mrb::Irep *> all;
  std::vector<const mrb::Irep *> todo{&root};
  while (!todo.empty()) {
    const mrb::Irep *irep = todo.back();
    todo.pop_back();
    all.push_back(irep);
    for (const mrb::Irep &child : irep->reps) todo.push_back(&child);
  }
  return all;
}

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
// A literal `keyword_init: true` (false, nil) may follow the names: its value is in the register after its key's. A String literal
// may come before them, the class's name (`Struct.new("Point", :x, :y)`): the names are then one fewer than the arguments.
// kwinit: keyword_init: true, false or nil after the names (1, 2, 0).
unsigned block_reg(unsigned a, unsigned n, unsigned k);
// The GETCONSTs of a class whose `new` makes Struct classes as Struct.new does: `class Options < Struct` with no members of its own
// (mark_struct_factories; mrbbc_struct_new checks the receiver again)
std::set<std::pair<const mrb::Irep *, std::size_t>> g_struct_factory_sites;
bool struct_factory(const mrb::Irep &irep, const mrb::Insn &in) {
  return (in.op == mrb::OP_GETCONST && sym_at(irep, in.args[1], in.pc) == "Struct") || g_struct_factory_sites.count({&irep, in.pc}) != 0;
}
std::vector<std::string> struct_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i, int *kwinit = nullptr) {
  const mrb::Insn &in = insns[i];
  if ((in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB) || sym_at(irep, in.args[1], in.pc) != "new") return {};
  const unsigned n = in.args[2] & 0x0f;
  const unsigned kws = in.args[2] >> 4;
  if (kws > 1 || n == 0) return {};
  if (n == 15) {
    // more than fourteen arguments: the literal names are an Array made right before the call (ARRAY R[a+1] count, after
    // the LOADSYMs of R[a+1]..R[a+count]); no block, no keywords, no String name first
    if (kws != 0 || in.op != mrb::OP_SEND || i == 0) return {};
    std::size_t j = i;
    if (ext_prefix(insns[j - 1]) && --j == 0) return {};
    const mrb::Insn &ary = insns[--j];
    if (ary.op != mrb::OP_ARRAY || ary.args.at(0) != in.args[0] + 1 || ary.args.at(1) == 0) return {};
    const unsigned count = ary.args.at(1);
    std::vector<std::string> names(count);
    for (unsigned k = count; k > 0; --k) {
      if (j > 0 && ext_prefix(insns[j - 1])) --j;
      if (j == 0) return {};
      const mrb::Insn &ld = insns[--j];
      if (ld.op != mrb::OP_LOADSYM || ld.args[0] != in.args[0] + k) return {};
      names[k - 1] = sym_at(irep, ld.args[1], ld.pc);
      if (!plain_symbol(names[k - 1])) return {};
    }
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j == 0) return {};
    const mrb::Insn &recv = insns[--j];
    if (recv.args.empty() || recv.args[0] != in.args[0] || !struct_factory(irep, recv)) return {};
    return names;
  }
  std::vector<std::string> names(n);
  std::size_t j = i;
  // with a literal block (SENDB): the BLOCK into the block register is right before the call
  if (in.op == mrb::OP_SENDB) {
    if (j == 0 || insns[j - 1].op != mrb::OP_BLOCK || insns[j - 1].args[0] != block_reg(in.args[0], n, kws)) return {};
    --j;
  }
  if (kws == 1) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j < 2) return {};
    const mrb::Insn &val = insns[--j];
    if ((val.op != mrb::OP_LOADTRUE && val.op != mrb::OP_LOADFALSE && val.op != mrb::OP_LOADNIL) || val.args[0] != in.args[0] + n + 2) return {};
    if (ext_prefix(insns[j - 1])) --j;
    if (j == 0) return {};
    const mrb::Insn &key = insns[--j];
    if (key.op != mrb::OP_LOADSYM || key.args[0] != in.args[0] + n + 1 || sym_at(irep, key.args[1], key.pc) != "keyword_init") return {};
    if (kwinit != nullptr) *kwinit = val.op == mrb::OP_LOADTRUE ? 1 : val.op == mrb::OP_LOADFALSE ? 2 : 0;
  }
  for (unsigned k = n; k > 0; --k) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;  // a LOADSYM(EXT2) of a symbol past 255, or the call's own prefix
    if (j == 0) return {};
    const mrb::Insn &ld = insns[--j];
    if (k == 1 && n > 1 && (ld.op == mrb::OP_STRING || ld.op == mrb::OP_FSTRING) && ld.args[0] == in.args[0] + 1) {
      names.erase(names.begin());
      break;
    }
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
  if (recv.args.empty() || recv.args[0] != in.args[0] || !struct_factory(irep, recv)) return {};
  return names;
}

// Struct.packed(a: :u32, b: :f64) (PACKED_STRUCT; docs/notes/mrbbc-packed-struct.md): the member names when the call at
// insns[i] has the constant Struct as its receiver, no positional argument and literal Symbol keywords whose values are
// literal Symbols naming a field type (packed_kind); empty otherwise. kinds gets each member's type code, the runtime's
// MRBBC_PK_*. The class is a Struct class (struct_sites) whose instances keep the members as raw bytes.
int packed_kind(const std::string &type) {
  static const char *const kinds[] = {"u8", "i8", "u16", "i16", "u32", "i32", "u64", "i64", "f32", "f64"};
  for (int k = 0; k < 10; ++k)
    if (type == kinds[k]) return k;
  return -1;
}
long packed_bytes(int kind) { return kind == 8 ? 4 : kind == 9 ? 8 : 1L << (kind / 2); }
std::vector<std::string> packed_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                                      std::vector<int> *kinds = nullptr) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SEND || sym_at(irep, in.args[1], in.pc) != "packed") return {};
  unsigned kws = in.args[2] >> 4;
  if ((in.args[2] & 0x0f) != 0 || kws == 0) return {};
  std::size_t j = i;
  if (kws == 15) {
    // more keywords than a call's operand counts: one HASH of the pairs, right before the call
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j == 0) return {};
    const mrb::Insn &h = insns[--j];
    if (h.op != mrb::OP_HASH || h.args[0] != in.args[0] + 1 || h.args[1] == 0) return {};
    kws = h.args[1];
  }
  std::vector<std::string> names(kws);
  std::vector<int> types(kws);
  auto literal = [&](unsigned reg, std::string &out) {
    if (j > 0 && ext_prefix(insns[j - 1])) --j;
    if (j == 0) return false;
    const mrb::Insn &ld = insns[--j];
    if (ld.op != mrb::OP_LOADSYM || ld.args[0] != reg) return false;
    out = sym_at(irep, ld.args[1], ld.pc);
    return true;
  };
  std::set<std::string> seen;
  for (unsigned k = kws; k > 0; --k) {
    std::string type, name;
    if (!literal(in.args[0] + 2 * k, type) || !literal(in.args[0] + 2 * k - 1, name)) return {};
    const int kind = packed_kind(type);
    if (kind < 0 || !plain_symbol(name) || !seen.insert(name).second) return {};
    types[k - 1] = kind;
    names[k - 1] = name;
  }
  if (j > 0 && ext_prefix(insns[j - 1])) --j;
  if (j == 0) return {};
  const mrb::Insn &recv = insns[--j];
  if (recv.op != mrb::OP_GETCONST || recv.args[0] != in.args[0] || sym_at(irep, recv.args[1], recv.pc) != "Struct") return {};
  if (kinds != nullptr) *kinds = types;
  return names;
}

// A Struct.new whose member names are not literal (`Struct.new(*NAMES) { }`, `keyword_init: flag`): R[a] is the constant Struct, set
// by the last instruction before the call that writes it. The class is made at run time (mrbbc_struct_new_dyn).
bool struct_dyn_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if ((in.op != mrb::OP_SEND && in.op != mrb::OP_SENDB) || sym_at(irep, in.args[1], in.pc) != "new") return false;
  if (!struct_names(irep, insns, i).empty()) return false;
  for (std::size_t j = i; j-- > 0;) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN) return false;
    if (p.args.empty() || p.args[0] != in.args[0]) continue;
    return struct_factory(irep, p);
  }
  return false;
}

// The calls on a singleton class that the lowering takes (singleton_alias_site's kind): alias_method(new, old),
// remove_method(names) whose value is not read, class_eval or module_eval of a literal block that does not read its self
// (self_free_block) and define_method (a self call of the send family with the literal name too).
constexpr int kSclAlias = 0, kSclRemove = 1, kSclEval = 2, kSclDefine = 3, kSclPrepend = 4;

// A literal block whose body only defines methods (TDEF) and loads literals, with no parameter: its self (a singleton class
// in CRuby) is never read, so the block may run with the object as self, the defs going to its singleton (instance_blocks).
bool self_free_block(const mrb::Irep &body) {
  for (const mrb::Insn &p : decode_lowered(body)) {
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
      else if (p.op == mrb::OP_SEND && (call == "send" || call == "__send__" || call == "public_send") && n == 3 &&
               literal_name(irep, insns, j, a + 1, lit) && lit == "alias_method")
        found = kSclAlias;  // `singleton_class.send :alias_method, :new, :old` (concurrent-ruby's Condition)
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
  if (in.op != mrb::OP_SENDB || sym_at(irep, in.args[1], in.pc) != "new") return nullptr;
  const unsigned n = in.args[2] & 0x0f, k = in.args[2] >> 4;
  if (i == 0 || insns[i - 1].op != mrb::OP_BLOCK || insns[i - 1].args[0] != block_reg(in.args[0], n, k)) return nullptr;
  const mrb::Irep *blk = &child_at(irep, insns[i - 1].args[1], insns[i - 1].pc);
  if (!struct_names(irep, insns, i).empty() || struct_dyn_site(irep, insns, i)) return blk;
  if (n > 1 || k != 0) return nullptr;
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

// A call to_enum(:m, args) or enum_for at insns[i] (SSEND or SSEND0 R[a], or SEND or SEND0 on the receiver R[a]; no keywords,
// no splat) whose value is only the receiver of an each with a block (or, with a receiver, a map) (SENDB R[a] :each 0 right after it, the instructions between them setting registers past
// R[a], no jump into them): the index of the each; 0 otherwise.
std::size_t enum_each_site(const std::vector<mrb::Insn> &insns, const mrb::Irep &irep, std::size_t i) {
  const mrb::Insn &in = insns[i];
  const bool self_call = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0;
  if (!self_call && in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0) return 0;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "to_enum" && name != "enum_for") return 0;
  if ((in.op == mrb::OP_SSEND || in.op == mrb::OP_SEND) && ((in.args[2] >> 4) != 0 || (in.args[2] & 0x0f) == 15)) return 0;
  const unsigned a = in.args[0];
  for (std::size_t j = i + 1; j < insns.size() && j <= i + 3; ++j) {
    const mrb::Insn &p = insns[j];
    if (is_jump_op(p.op) || p.op == mrb::OP_RETURN || p.op == mrb::OP_RETURN_BLK || p.op == mrb::OP_BREAK) return 0;
    // (an explicit receiver's to_enum also feeds map, which collects the block's values: mrbbc_enum_map)
    if (p.op == mrb::OP_SENDB && p.args[0] == a &&
        (sym_at(irep, p.args[1], p.pc) == "each" || (!self_call && sym_at(irep, p.args[1], p.pc) == "map")) && p.args[2] == 0) {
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
// The attr_reader, attr_writer or attr_accessor a call makes: the call itself (an SSEND of that name), or a send, __send__ or
// public_send of a literal attr_* name on self (`send(:attr_accessor, :z)`, whose names are the arguments after it). Empty
// otherwise.
std::string attr_call_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND || (in.args[2] >> 4) != 0) return {};
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor") return name;
  if (name != "send" && name != "__send__" && name != "public_send") return {};
  const unsigned n = in.args[2] & 0x0f;
  std::string lit;
  if (n < 2 || n == 15 || !literal_name(irep, insns, i, in.args[0] + 1, lit)) return {};
  return lit == "attr_reader" || lit == "attr_writer" || lit == "attr_accessor" ? lit : std::string();
}

std::vector<std::string> attr_names(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                                    std::size_t *first = nullptr) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND) return {};
  const std::string call = attr_call_name(irep, insns, i);
  if (call.empty()) return {};
  // through a send, the names are R[a+2..] (R[a+1] is the attr_* name): base is the register before the first name
  const bool via_send = sym_at(irep, in.args[1], in.pc) != call;
  const unsigned base = in.args[0] + (via_send ? 1 : 0);
  unsigned n = in.args[2] & 0x0f;
  if ((in.args[2] >> 4) != 0 || n == 0) return {};
  if (via_send) n -= 1;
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
    if (ld->op == mrb::OP_MOVE && ld->args[0] == base + k) {
      if (j == 0) return {};
      const unsigned local = ld->args[1];
      ld = &insns[--j];
      if ((ld->op != mrb::OP_LOADSYM && ld->op != mrb::OP_SYMBOL) || ld->args[0] != local) return {};
    } else if ((ld->op != mrb::OP_LOADSYM && ld->op != mrb::OP_SYMBOL) || ld->args[0] != base + k) {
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
  if ((name == "include" || name == "prepend" || name == "remove_method" || name == "undef_method") && sh.defined.count(name) == 0 &&
      in.op == mrb::OP_SSEND && in.args[2] >= 1 && in.args[2] != 15 && (in.args[2] >> 4) == 0)
    return true;
  const bool bare = in.op == mrb::OP_SSEND0 || in.args[2] == 0;
  return (bare || (in.op == mrb::OP_SSEND && (in.args[2] >> 4) == 0 && sh.defined.count(name) == 0)) &&
         (name == "private" || name == "public" || name == "protected");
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

// A self call in an ordinary block of a `class << obj` body (not inside an instance_eval/class_eval/Class.new/define_method
// block): the block's self is the body's, so the call is on the singleton class of R0, as sclass_singleton_call's are
const mrb::Irep *sclass_home(const Shared &sh, const mrb::Irep &irep, Kind kind);
bool sclass_block_eval(const Shared &sh, const mrb::Irep &irep, Kind kind, const mrb::Insn &in) {
  if (kind != Kind::Block || sclass_home(sh, irep, kind) == nullptr) return false;
  if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0 && in.op != mrb::OP_SSENDB) return false;
  for (const mrb::Irep *b = &irep; sh.block_ids.count(b) != 0;) {
    if (sh.instance_blocks.count(b) != 0 || sh.class_blocks.count(b) != 0) return false;
    auto it = sh.creator.find(b);
    if (it == sh.creator.end()) return false;
    b = it->second;
  }
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor" || name == "attr") return false;
  if (name == "define_method" && (in.args[2] >> 4) == 0 &&
      ((in.op == mrb::OP_SSENDB && (in.args[2] & 0x0fu) == 1) || (in.op == mrb::OP_SSEND && (in.args[2] & 0x0fu) == 2)))
    return false;
  if (sh.defined.count(name) == 0 &&
      (name == "require" || name == "require_relative" || name == "raise" || name == "fail" || name == "define_singleton_method"))
    return false;
  return true;
}

// Whether the SETCONST insns[i] names an Array literal made just before it, of a constant with singleton methods (sdef_consts)
bool sets_own_array(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  if (sh.sdef_consts.empty() || i == 0 || sh.sdef_consts.count(sym_at(irep, insns[i].args.at(1), insns[i].pc)) == 0) return false;
  const mrb::Insn &made = insns[i - 1];
  return (made.op == mrb::OP_ARRAY || made.op == mrb::OP_ARRAY2) && made.args.at(0) == insns[i].args.at(0);
}

// A self call in a `class << obj` body that is none of the calls sclass_call lowers (attr_*, private ...) and none of the
// Kernel functions the body's self does not matter to: the call is a call on the body's self, the singleton class of the object
// (`class << self; delegate :a, to: :b; end`, private_constant, ruby2_keywords, a gem's class macro), lowered as an explicit call
// on mrbbc_singleton_class(self) that may reach a private method (SendMode::kSelf).
bool sclass_singleton_call(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (sh.sclass_bodies.count(&irep) == 0) return false;
  if (in.op != mrb::OP_SSEND && in.op != mrb::OP_SSEND0 && in.op != mrb::OP_SSENDB) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  // (a computed attr_* name is a run-time accessor of the class's own body: refused as before)
  if (name == "attr_reader" || name == "attr_writer" || name == "attr_accessor" || name == "attr") return false;
  if (sh.defined.count(name) == 0 && (name == "define_method" || name == "require" || name == "require_relative" ||
                                      name == "raise" || name == "fail" || name == "define_singleton_method"))
    return false;
  std::size_t first = i;
  return !sclass_call(sh, irep, insns, i, first);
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

// The `->` lambda body the block irep is in, with no `lambda { }` or define_method block between them; nullptr for none.
const mrb::Irep *enclosing_arrow(const Shared &sh, const mrb::Irep &irep) {
  for (const mrb::Irep *b = &irep; sh.block_ids.count(b) != 0;) {
    const auto lit = sh.literal_block_of.find(b);
    if (lit != sh.literal_block_of.end() && sh.defined.count(lit->second) == 0) return nullptr;
    if (b != &irep && sh.lambda_bodies.count(b) != 0) return b;
    const auto cr = sh.creator.find(b);
    if (cr == sh.creator.end()) return nullptr;
    b = cr->second;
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
// class when it runs in a class body or a class method (mrbbc_attr_dyn raises NoMethodError for any other self), or in a method
// (a class method, or the initialize of a subclass of Module). Such a
// call defines run-time accessors (Shared::dyn_reader, dyn_writer).
const char *const kAttrCalls[] = {"attr", "attr_reader", "attr_writer", "attr_accessor"};
// A program that defines an attr_reader, attr_writer or attr_accessor itself (stripe, net-imap): a literal accessor of a class may
// be that method's instead, so no call is bound to one.
// (Not an instance method of a class of the program whose chain is its own classes up to Object: `def attr(name)` of a plain
// class answers its instances, never the class object an `attr :x` in a class body is sent to. A singleton method, a top-level
// def, a module's method (it may be extended) and a class under Module or with mixins may.)
std::string method_home_raw(const Shared &sh, int m);
bool class_chain(const Shared &sh, const std::string &start, std::vector<std::string> &chain);
std::string body_cref(const Shared &sh, const mrb::Irep *body);
bool own_attr_call(const Shared &sh) {
  for (const char *s : kAttrCalls) {
    if (sh.defined.count(s) == 0) continue;
    if (g_module_mode) return true;
    // (every def of the name must be such a method: an accessor of the name, or a def this does not find, is taken as one that may)
    bool found = false;
    for (std::size_t m = 0; m < sh.methods.size(); ++m) {
      const mrb::Irep *body = sh.methods[m];
      const auto mn = body == nullptr ? sh.method_names.end() : sh.method_names.find(body);
      if (mn == sh.method_names.end() || mn->second != s) continue;
      found = true;
      std::string home = method_home_raw(sh, static_cast<int>(m));
      for (std::size_t bar = home.find('|'); bar != std::string::npos; bar = home.find('|')) home.replace(bar, 1, "::");
      std::vector<std::string> chain;
      if (home.empty() || !class_chain(sh, home, chain)) return true;
      for (const mrb::Irep *mb : sh.module_bodies) {
        if (body_cref(sh, mb) == home) return true;
      }
    }
    if (!found) return true;
  }
  return false;
}
// Its super is Module's own attr_*, which defines the run-time accessors.
void own_attr_prepare(Shared &sh) {
  if (!own_attr_call(sh)) return;
  sh.acc_owners.clear();
  sh.dyn_any_scope = sh.dyn_other_scope = true;
  for (int *id : {&sh.dyn_reader, &sh.dyn_writer}) {
    if (*id >= 0) continue;
    *id = next_method_id(sh);
    sh.methods.push_back(nullptr);
  }
}
// What the collected names ask for before the plans.
// singleton_class and the call on it are lowered as one (singleton_alias_site) only when neither name is a method of the program: such
// a call is dispatched on the real singleton class (ActiveSupport defines Kernel#class_eval).
void prune_singleton_pairs(Shared &sh) {
  const auto dispatched = [&](const std::string &name) { return sh.defined.count(name) != 0 || sh.native_names.count(name) != 0; };
  for (const Shared::SingletonPair &p : sh.singleton_pairs) {
    if (!dispatched("singleton_class") && !dispatched(p.name)) continue;
    sh.singleton_class_sites.erase({p.irep, p.made});
    sh.singleton_alias_sites.erase({p.irep, p.call});
    sh.singleton_calls.erase({p.irep, p.call});
    if (p.block != nullptr) sh.instance_blocks.erase(p.block);
  }
  sh.singleton_pairs.clear();
}
void after_collect(Shared &sh) {
  // (an extension's method_missing answers calls as the program's does: google-protobuf's messages)
  if (sh.native_names.count("method_missing") != 0) sh.defined.insert("method_missing");
  own_attr_prepare(sh);
  // CORE_REDEF_LOWER: with an each of the program's own, Enumerable's names run on it: no rule takes them for the core's
  if (g_redef.each_mask != 0) sh.defined.insert(redef_enumerable_names().begin(), redef_enumerable_names().end());
}
bool dyn_attr_site(const Shared &, const mrb::Irep &irep, Kind kind, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSEND || (in.args[2] >> 4) != 0) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (std::none_of(std::begin(kAttrCalls), std::end(kAttrCalls), [&](const char *s) { return name == s; })) return false;
  if (name == "attr") return kind == Kind::Class && (in.args[2] & 0x0f) != 0;  // (attr_reader's old name: always the run-time reader)
  if (kind == Kind::Block || kind == Kind::Method) return true;
  return kind == Kind::Class && attr_names(irep, insns, i).empty();  // (a `class <<` body's: its singleton class)
}

// A send, __send__ or public_send of a computed name in a function that has a String of "attr_...": its name may be attr_reader,
// attr_writer or attr_accessor (Shared::dyn_attr_send).
bool attr_send_site(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  const mrb::Insn &in = insns[i];
  if (!is_send(in.op)) return false;
  const std::string &name = sym_at(irep, in.args[1], in.pc);
  if (name != "send" && name != "__send__" && name != "public_send") return false;
  std::string literal;
  if (literal_name(irep, insns, i, in.args[0] + 1, literal)) return false;
  for (const mrb::Pool &p : irep.pool)
    if (p.kind == mrb::Pool::Kind::Str && p.s.rfind("attr_", 0) == 0) return true;
  return false;
}

// alias_method with two literal names (a Symbol or a String on the same lines as the call, as attr_names reads them):
// whether R[a+1] and R[a+2] are those, and the names when they are.
// Straight-line register writer before `before` (stops at jumps).
std::size_t straight_writer(const std::vector<mrb::Insn> &insns, std::size_t before, unsigned reg) {
  std::size_t j = before;
  while (j-- > 0) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op)) return insns.size();
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] == reg) return j;
  }
  return insns.size();
}

// Escape '*' for glob_match patterns.
std::string escape_pattern_stars(std::string s) {
  for (char &c : s) {
    if (c == '*') c = '?';
  }
  return s;
}

// If `reg` at `idx` holds a literal symbol or string (tracing through MOVE on a straight line), writes it to `out`.
bool literal_string_elem(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                         std::string &out) {
  unsigned r = reg;
  std::size_t cur = idx;
  for (int steps = 0; steps < 16; ++steps) {
    const std::size_t j = straight_writer(insns, cur, r);
    if (j >= insns.size()) return false;
    const mrb::Insn &w = insns[j];
    if (w.op == mrb::OP_MOVE) {
      r = w.args.at(1);
      cur = j;
      continue;
    }
    if (w.op == mrb::OP_LOADSYM) {
      out = sym_at(irep, w.args.at(1), w.pc);
      return true;
    }
    if (w.op == mrb::OP_SYMBOL) {
      const mrb::Pool &k = pool_at(irep, w.args.at(1), w.pc);
      if (k.kind != mrb::Pool::Kind::Str) return false;
      out = k.s;
      return true;
    }
    if (w.op == mrb::OP_STRING || w.op == mrb::OP_FSTRING) {
      const mrb::Pool &k = pool_at(irep, w.args.at(1), w.pc);
      if (k.kind != mrb::Pool::Kind::Str) return false;
      out = k.s;
      return true;
    }
    return false;
  }
  return false;
}

// If `reg` at `idx` holds a literal array of symbols/strings (or a constant holding one), writes its elements to `out`.
bool literal_string_array(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx,
                          unsigned reg, std::vector<std::string> &out) {
  unsigned r = reg;
  std::size_t cur = idx;
  for (int steps = 0; steps < 16; ++steps) {
    const std::size_t j = straight_writer(insns, cur, r);
    if (j >= insns.size()) return false;
    const mrb::Insn &w = insns[j];
    if (w.op == mrb::OP_MOVE) {
      r = w.args.at(1);
      cur = j;
      continue;
    }
    if (w.op == mrb::OP_ARRAY || w.op == mrb::OP_ARRAY2) {
      const unsigned src = w.op == mrb::OP_ARRAY ? w.args.at(0) : w.args.at(1);
      const unsigned count = w.op == mrb::OP_ARRAY ? w.args.at(1) : w.args.at(2);
      out.clear();
      out.reserve(count);
      for (unsigned k = 0; k < count; ++k) {
        std::string elem;
        if (!literal_string_elem(irep, insns, j, src + k, elem)) return false;
        out.push_back(std::move(elem));
      }
      return !out.empty();
    }
    if (w.op == mrb::OP_GETCONST || w.op == mrb::OP_GETMCNST) {
      const std::string cname = sym_at(irep, w.args.at(1), w.pc);
      if (sh.const_string_arrays_bad.count(cname) != 0) return false;
      const auto it = sh.const_string_arrays.find(cname);
      if (it == sh.const_string_arrays.end()) return false;
      out = it->second;
      return !out.empty();
    }
    return false;
  }
  return false;
}

std::set<std::size_t> landing_pcs(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns);
// const_strings: the constant cname that insns[at] assigns
void const_string_scan(Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t at, const std::string &cname) {
  const std::size_t j = before(insns, at);
  bool ok = j < insns.size() && insns[j].op == mrb::OP_FSTRING && insns[at].op == mrb::OP_SETCONST && insns[j].args.at(0) == insns[at].args.at(0) &&
            sh.const_strings_bad.count(cname) == 0;
  if (ok) {
    const mrb::Pool &k = pool_at(irep, insns[j].args.at(1), insns[j].pc);
    const auto old = sh.const_strings.find(cname);
    ok = k.kind == mrb::Pool::Kind::Str && (old == sh.const_strings.end() || old->second == k.s) &&
         landing_pcs(irep, insns).count(insns[at].pc) == 0;  // (not one side of a `?:` or a ||=)
    if (ok) sh.const_strings[cname] = k.s;
  }
  if (!ok) {
    sh.const_strings.erase(cname);
    sh.const_strings_bad.insert(cname);
  }
}

// Whether an instruction of the body (or a SETUPVAR of a block in it) may write the parameter's register
bool param_assigned(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, unsigned reg) {
  for (const mrb::Insn &w : insns) {
    if (!w.args.empty() && w.op != mrb::OP_ENTER && !is_jump_op(w.op) && w.args[0] == reg) return true;
  }
  for (const mrb::Irep *b : irep_tree(irep)) {
    if (b == &irep) continue;
    for (const mrb::Insn &w : decode_lowered(*b)) {
      if (w.op == mrb::OP_SETUPVAR) return true;
    }
  }
  return false;
}

// If `reg` at `idx` holds parameter `1 <= p <= req` of `irep` (tracing through MOVE with no intervening overwrite), returns `p`, else 0.
unsigned param_of_reg(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  Params params;
  if (!body_params(irep, params) || params.req <= 0) return 0;
  unsigned r = reg;
  std::size_t cur = idx;
  for (int steps = 0; steps < 16; ++steps) {
    const std::size_t j = straight_writer(insns, cur, r);
    if (j == insns.size()) {
      // No writer on straight line; if no jump intervened back to entry, check if r is a required param.
      bool jumped = false;
      for (std::size_t k = 0; k < cur; ++k) {
        if (is_jump_op(insns[k].op)) {
          jumped = true;
          break;
        }
      }
      if (r < 1 || static_cast<long>(r) > params.req) return 0;
      // (a jump before it, `define_method(name) if test`, changes nothing of a parameter that nothing assigns)
      if (jumped && param_assigned(irep, insns, r)) return 0;
      return r;
    }
    const mrb::Insn &w = insns[j];
    if (w.op == mrb::OP_ENTER && r >= 1 && static_cast<long>(r) <= params.req) return r;
    if (w.op == mrb::OP_MOVE) {
      r = w.args.at(1);
      cur = j;
      continue;
    }
    return 0;
  }
  return 0;
}

// The name a define_method's first argument (register reg, at insn idx) holds, as a pattern: the literal, or for a string
// interpolation the pieces of its STRING and STRCAT run, with '\x01' when a piece is a single required parameter `param_out`
// and '*' for any other non-literal piece.
bool name_pattern(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg,
                  std::string &pattern, unsigned *param_out = nullptr) {
  if (param_out != nullptr) *param_out = 0;
  auto writer = [&](std::size_t before, unsigned r) -> std::size_t {
    std::size_t j = before;
    while (j-- > 0) {
      const mrb::Insn &w = insns[j];
      if (is_jump_op(w.op) || ext_prefix(w) || w.args.empty()) continue;
      if (w.args[0] == r) return j;
    }
    return insns.size();
  };
  auto literal_of = [&](std::size_t j) -> std::string {
    const mrb::Pool &k = pool_at(irep, insns[j].args.at(1), insns[j].pc);
    return k.kind == mrb::Pool::Kind::Str ? escape_pattern_stars(k.s) : std::string("*");
  };
  if (param_out != nullptr) {
    if (const unsigned p = param_of_reg(irep, insns, idx, reg)) {
      pattern = "\x01";
      *param_out = p;
      return true;
    }
  }
  const std::size_t last = writer(idx, reg);
  if (last >= insns.size()) return false;
  const mrb::Insn &ld = insns[last];
  if (ld.op == mrb::OP_LOADSYM) {
    pattern = escape_pattern_stars(sym_at(irep, ld.args.at(1), ld.pc));
    return true;
  }
  if (ld.op == mrb::OP_SYMBOL) {
    const mrb::Pool &k = pool_at(irep, ld.args.at(1), ld.pc);
    if (k.kind != mrb::Pool::Kind::Str) return false;
    pattern = escape_pattern_stars(k.s);
    return true;
  }
  if (ld.op != mrb::OP_STRCAT && ld.op != mrb::OP_STRING && ld.op != mrb::OP_FSTRING) return false;
  // the run: from the STRING that starts reg (the last one before the call that is not followed by a jump) to the call
  std::size_t start = insns.size();
  for (std::size_t j = last + 1; j-- > 0;) {
    const mrb::Insn &w = insns[j];
    if (is_jump_op(w.op)) return false;
    if (ext_prefix(w) || w.args.empty() || w.args[0] != reg) continue;
    if (w.op == mrb::OP_STRING || w.op == mrb::OP_FSTRING) {
      start = j;
      break;
    }
    if (w.op != mrb::OP_STRCAT) return false;
  }
  if (start >= insns.size()) return false;
  pattern.clear();
  unsigned tracked_param = 0;
  for (std::size_t t = start; t < idx; ++t) {
    const mrb::Insn &w = insns[t];
    if (is_jump_op(w.op)) return false;
    if (ext_prefix(w) || w.args.empty()) continue;
    if (w.args[0] == reg) {
      if (w.op == mrb::OP_STRING || w.op == mrb::OP_FSTRING) {
        if (t == start) {
          pattern += literal_of(t);
          continue;
        }
        return false;
      }
      if (w.op != mrb::OP_STRCAT) return false;
      // the piece appended: the value R[reg+1] holds, a literal, a tracked parameter, or unknown
      const std::size_t p = writer(t, reg + 1);
      if (p < insns.size() && (insns[p].op == mrb::OP_STRING || insns[p].op == mrb::OP_FSTRING) && insns[p].args[0] == reg + 1) {
        pattern += literal_of(p);
      } else if (param_out != nullptr) {
        const unsigned pr = param_of_reg(irep, insns, t, reg + 1);
        if (pr > 0 && (tracked_param == 0 || tracked_param == pr)) {
          tracked_param = pr;
          pattern += '\x01';
        } else {
          pattern += '*';
        }
      } else {
        pattern += '*';
      }
      continue;
    }
    if (w.args[0] < reg) return false;  // a write below reg (a multi-register write could reach it): not a straight run
  }
  if (param_out != nullptr) *param_out = tracked_param;
  return true;
}

// glob_match: whether name fits pattern, where each '*' stands for any run of characters (including none).
bool glob_match(const std::string &pattern, const std::string &name) {
  std::size_t p = 0, n = 0, star = std::string::npos, mark = 0;
  while (n < name.size()) {
    if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      mark = n;
    } else if (p < pattern.size() && pattern[p] == name[n]) {
      ++p;
      ++n;
    } else if (star != std::string::npos) {
      p = star + 1;
      n = ++mark;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}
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
    arith = arith || arith_op(in.op);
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
    for (const mrb::Insn &b : decode_lowered(irep.reps[prev.args.at(1)])) {
      if (arith_op(b.op)) sh.fitems = true;
    }
  }
}

// The static define_method (Shared::static_dm). A `define_method(name) { ... }` in a class body, with a literal name and block,
// is a method of its own when it runs once with the class body and its body is closed: it reads and writes no local of an
// enclosing scope, yields to no block, makes no super call and no non-local return, and calls none of the names that see the
// method's own block or frame. Its def row is then static data (mrbbc_def_table), as a def's is, with no block and no proc
// made at run time. Returns the body and sets name, or nullptr for a site that stays dynamic.
// The body's own code and its blocks (depth 0 and deeper): an upvar reaches past the body when its level is past the depth.
bool dm_body_closed(const mrb::Irep &body, unsigned depth) {
  for (const mrb::Insn &in : decode_lowered(body)) {
    switch (in.op) {
      case mrb::OP_GETUPVAR: case mrb::OP_SETUPVAR:
        if (in.args.at(2) > depth) return false;
        break;
      case mrb::OP_RETURN_BLK:  // the body's own return leaves the method; in a block of it, a return leaves the method too: refused
        if (depth != 0) return false;
        break;
      case mrb::OP_BLKPUSH: case mrb::OP_SUPER: case mrb::OP_ARGARY: case mrb::OP_BREAK:
      case mrb::OP_DEF: case mrb::OP_TDEF: case mrb::OP_SDEF: case mrb::OP_CLASS: case mrb::OP_MODULE: case mrb::OP_SCLASS:
      case mrb::OP_EXEC:
        return false;
      case mrb::OP_RETURN:
        // the body's value (kind 0) and a return from the body (kind 2, a return in its own block) leave the method; a break does not
        if (in.args.size() > 1 && in.args[1] != 0 && (in.args[1] != 2 || depth != 0)) return false;
        break;
      case mrb::OP_SEND: case mrb::OP_SENDB: case mrb::OP_SSEND: case mrb::OP_SSENDB:
      case mrb::OP_SEND0: case mrb::OP_SSEND0: {
        const std::string &call = sym_at(body, in.args[1], in.pc);
        if (call == "block_given?" || call == "binding" || call == "__method__" || call == "local_variables" ||
            call == "define_method" || call == "define_singleton_method" || call == "yield")
          return false;
        break;
      }
      default: break;
    }
  }
  for (const mrb::Irep &r : body.reps)
    if (!dm_body_closed(r, depth + 1)) return false;
  return true;
}

// The site runs once with its class body: no jump skips over it or returns to before it, and no exception handler covers it.
bool dm_site_once(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t pc) {
  for (const mrb::Catch &h : irep.catches)
    if (h.begin <= pc && pc < h.end) return false;
  for (const mrb::Insn &j : insns) {
    if (j.op != mrb::OP_JMP && j.op != mrb::OP_JMPUW && j.op != mrb::OP_JMPIF && j.op != mrb::OP_JMPNOT && j.op != mrb::OP_JMPNIL)
      continue;
    const std::uint32_t off = (j.op == mrb::OP_JMP || j.op == mrb::OP_JMPUW) ? j.args.at(0) : j.args.at(1);
    const std::size_t t = jump_target(j, s16(off));
    if (j.pc < pc && pc < t) return false;  // a jump forward over the site
    if (t <= pc && pc < j.pc) return false;  // a jump back over it (a loop)
  }
  return true;
}

const mrb::Irep *static_dm_body(const Shared &sh, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i,
                                std::string &name) {
  const mrb::Insn &in = insns[i];
  if (in.op != mrb::OP_SSENDB || in.args[2] != 1 || sh.sclass_bodies.count(&irep) != 0) return nullptr;  // self, one argument
  if (sym_at(irep, in.args[1], in.pc) != "define_method") return nullptr;
  const std::size_t p = before(insns, i);
  if (p == insns.size() || insns[p].op != mrb::OP_BLOCK || insns[p].args[0] != block_reg(in.args[0], 1, 0)) return nullptr;
  if (!literal_name(irep, insns, i, in.args[0] + 1, name) || !plain_symbol(name)) return nullptr;
  const mrb::Irep &body = child_at(irep, insns[p].args[1], insns[p].pc);
  Params bp;
  if (!body_params(body, bp) || !block_param_unread(body, bp, true)) return nullptr;
  if (!dm_site_once(irep, insns, in.pc) || !dm_body_closed(body, 0)) return nullptr;
  if (!def_row_fits({name, 0, bp.req + bp.post, bp.rest != 0 ? -1L : bp.len(), static_cast<int>(bp.kd) | (fast_params(bp) ? 2 : 0)}))
    return nullptr;
  return &body;
}

// `attr_accessor(*FIELDS)` (and attr_reader, attr_writer) of a constant assigned a literal Symbol or String array: the names are
// still defined at run time, from the Array the constant holds then (mrbbc_attr_dyn), but the lowering counts them as names the
// program defines, so a call of one looks a method up first instead of being bound to a builtin of the name (`metadata.name`
// beside Module#name). A wrong or missing hint cannot bind a call to the wrong method: a name that is not hinted is refused at run
// time as before (mrbbc_dyn_shadow), and a hinted name that is never defined is dispatched as any program name is.
void hint_const_attr_names(Shared &sh) {
  for (const auto &site : sh.dyn_attr_calls) {
    const mrb::Irep &irep = *site.first;
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    const std::size_t i = site.second;
    const std::string call = sym_at(irep, insns[i].args[1], insns[i].pc);
    // the argument-setting instructions before the call: the splatted constant is read there
    for (std::size_t j = i; j > 0 && i - j < 8;) {
      const mrb::Insn &w = insns[--j];
      if (w.op == mrb::OP_SSEND || w.op == mrb::OP_SEND || w.op == mrb::OP_SEND0 || w.op == mrb::OP_SSEND0) break;
      if (w.op != mrb::OP_GETCONST) continue;
      const auto it = sh.const_string_arrays.find(sym_at(irep, w.args.at(1), w.pc));
      if (it == sh.const_string_arrays.end()) continue;
      for (const std::string &attr : it->second) {
        if (!plain_symbol(attr)) continue;
        for (bool writer : {false, true}) {
          if (writer ? call == "attr_reader" : call == "attr_writer") continue;
          const std::string mname = writer ? attr + "=" : attr;
          sh.defined.insert(mname);
          sh.in_class.insert(mname);
        }
      }
    }
  }
}

// ATTR_VALUE: whether nothing reads the value of the attr_* call insns[i] of a class body (defined with prune's Scan).
bool attr_value_dead(const mrb::Irep *root, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i);

// The rest of the lowering, in the order it is defined: one translation unit, so a part sees everything above it.
bool kw_rec_on();  // KW_REC (defined with KW_REBUILD below)
std::string kw_direct_table(const Shared &sh);
bool kw_direct_body(const mrb::Irep &body, std::vector<std::string> *names = nullptr, std::size_t *nreq = nullptr);
#include "mrb_lower_passes.hpp"
bool core_module_method(const Shared &sh, const std::string &name);  // (mrb_lower_plans.hpp)
#include "mrb_lower_rows.hpp"
#include "mrb_lower_send.hpp"
#include "mrb_lower_struct_flow.hpp"
#include "mrb_lower_plans.hpp"
#include "mrb_lower_vec.hpp"
#include "mrb_lower_struct_prepare.hpp"
#include "mrb_lower_type_flow.hpp"

// KW_REBUILD. A body with named keywords and no `**` parameter ends its keyword prologue, after KEYEND, by building a Hash
// of the keywords' values and moving it into the keyword register (codegen.c; mrbc_rb's method_keywords): a LOADSYM and a
// MOVE per keyword into temporaries, HASH, MOVE. vm.c reads that register for a zsuper; the lowering's ARGARY builds the
// Hash a zsuper passes from the keywords' registers themselves, and nothing in the source can name the register (a body
// without a `**` parameter cannot write `**`). So each call allocated a Hash that nothing reads.
// The instructions become NOPs when no instruction of the body reads the register (by each opcode's reads, reg_use; an
// opcode that table does not model keeps the Hash, but for the ones known to read only their operands) and no block in the
// body's subtree reaches it (GETUPVAR or SETUPVAR of that register at any level, an ARGARY, a call of binding). This is a
// property of the body's own bytecode: it assumes nothing about the rest of the program. --no-kw-rebuild-elide keeps them.
static bool kw_rebuild_reached_below(const mrb::Irep &irep, unsigned dict) {
  for (const mrb::Irep &child : irep.reps) {
    for (const mrb::Insn &in : mrb::decode_iseq(child)) {
      if (in.op == mrb::OP_ARGARY) return true;
      if ((in.op == mrb::OP_GETUPVAR || in.op == mrb::OP_SETUPVAR) && in.args.size() >= 2 && in.args[1] == dict) return true;
      if (is_send(in.op) && in.args.size() >= 2 && (in.args[1] >= child.syms.size() || child.syms[in.args[1]] == "binding"))
        return true;
    }
    if (kw_rebuild_reached_below(child, dict)) return true;
  }
  return false;
}

void elide_kw_rebuild(const mrb::Irep &irep, std::vector<mrb::Insn> &insns) {
  const std::size_t n = insns.size();
  std::size_t first = n, last = n;
  unsigned dict = 0;
  for (std::size_t i = 0; i < n && first == n; ++i) {
    if (insns[i].op != mrb::OP_KEYEND) continue;
    // the pairs, HASH base k, MOVE dict base
    std::size_t j = i + 1;
    unsigned base = 0, k = 0;
    for (; j + 1 < n && insns[j].op == mrb::OP_LOADSYM && insns[j + 1].op == mrb::OP_MOVE; j += 2, ++k) {
      if (k == 0) base = insns[j].args[0];
      if (insns[j].args[0] != base + 2 * k || insns[j + 1].args[0] != base + 2 * k + 1) return;
    }
    if (k == 0 || j + 1 >= n || insns[j].op != mrb::OP_HASH || insns[j].args[0] != base || insns[j].args[1] != k) return;
    if (insns[j + 1].op != mrb::OP_MOVE || insns[j + 1].args[1] != base) return;
    dict = insns[j + 1].args[0];
    if (base < irep.nlocals || dict == 0 || dict >= irep.nlocals) return;
    first = i + 1;
    last = j + 1;
  }
  if (first == n) return;
  for (std::size_t i = 0; i < n; ++i) {
    const mrb::Insn &in = insns[i];
    if (i >= first && i <= last) continue;
    // no jump lands inside the run (it is straight-line code of the prologue)
    if (is_jump_op(in.op)) {
      const std::uint32_t off = (in.op == mrb::OP_JMP || in.op == mrb::OP_JMPUW) ? in.args.at(0) : in.args.at(1);
      const std::size_t t = jump_target(in, s16(off));
      if (t > insns[first].pc && t <= insns[last].pc) return;
    }
    switch (in.op) {
      // the keyword prologue itself; the opcodes reg_use does not model that read no register but their operands
      case mrb::OP_KEY_P: case mrb::OP_KARG: case mrb::OP_KEYEND: case mrb::OP_BLKPUSH: case mrb::OP_DEBUG:
        continue;
      case mrb::OP_EXCEPT: case mrb::OP_RAISEIF:
        if (in.args.at(0) == dict) return;
        continue;
      case mrb::OP_RESCUE:
        if (in.args.at(0) == dict || in.args.at(1) == dict) return;
        continue;
      default: break;
    }
    if (is_send(in.op) && in.args.size() >= 2 && (in.args[1] >= irep.syms.size() || irep.syms[in.args[1]] == "binding")) return;
    const RegUse u = reg_use(in);
    if (u.all) return;
    for (unsigned r : u.use) {
      if (r == dict) return;
    }
  }
  if (kw_rebuild_reached_below(irep, dict)) return;
  for (std::size_t i = first; i <= last; ++i) {
    insns[i].op = mrb::OP_NOP;
    insns[i].name = mrb::op_name(mrb::OP_NOP);
    insns[i].args.clear();
  }
}
// KW_REC (docs/notes/mrbbc-pathb.md, "Keywords without a Hash"). Whether a method's body reads its keyword register only by
// KEY_P, KARG and KEYEND: named keywords, no `**` parameter, and no other read of the register in the body (by each
// opcode's reads, as KW_REBUILD asks: the rebuild after KEYEND is gone, or nothing reads what it wrote) nor from a block
// below it. Such a body takes the keywords of a call as a record of the caller's registers (mrbrt.c's kwrec_*), and an
// empty record for a call without keywords, where bind made a Hash. This is a property of the body's own bytecode. names
// gets the keywords, the required ones first, and nreq their count.
bool kw_rec_on() {
  return g_kw_rec && compact_sends() && g_value_bytes == 8 && g_pointer_bytes == 8 && !g_rc_counts;
}
bool kw_direct_body(const mrb::Irep &body, std::vector<std::string> *names, std::size_t *nreq) {
  Params p;
  if (!body_params(body, p) || p.kd == 0 || p.kdict || nokey_body(body)) return false;
  const unsigned dict = static_cast<unsigned>(p.len() + 1);
  bool keyend = false;
  std::vector<std::string> opt;
  for (const mrb::Insn &in : decode_lowered(body)) {
    switch (in.op) {
      case mrb::OP_KEYEND:
        keyend = true;
        continue;
      case mrb::OP_KEY_P: {
        const std::string &name = sym_at(body, in.args[1], in.pc);
        if (std::find(opt.begin(), opt.end(), name) == opt.end()) opt.push_back(name);
        continue;
      }
      case mrb::OP_KARG: case mrb::OP_BLKPUSH: case mrb::OP_DEBUG:
        continue;
      case mrb::OP_EXCEPT: case mrb::OP_RAISEIF:
        if (in.args.at(0) == dict) return false;
        continue;
      case mrb::OP_RESCUE:
        if (in.args.at(0) == dict || in.args.at(1) == dict) return false;
        continue;
      default: break;
    }
    if (is_send(in.op) && in.args.size() >= 2 && (in.args[1] >= body.syms.size() || body.syms[in.args[1]] == "binding")) return false;
    const RegUse u = reg_use(in);
    if (u.all) return false;
    for (unsigned r : u.use) {
      if (r == dict) return false;
    }
  }
  if (!keyend || kw_rebuild_reached_below(body, dict)) return false;
  std::vector<std::string> all = required_keywords(body);
  const std::size_t req = all.size();
  all.insert(all.end(), opt.begin(), opt.end());
  if (all.empty() || all.size() > 64) return false;
  std::set<std::string> once(all.begin(), all.end());
  if (once.size() != all.size()) return false;
  for (const std::string &n : all) {
    if (n.empty() || n.size() > 200 || n.find_first_of(",;:") != std::string::npos) return false;
  }
  if (names != nullptr) *names = all;
  if (nreq != nullptr) *nreq = req;
  return true;
}

#include "mrb_lower_summ.hpp"
#include "mrb_lower_insn.hpp"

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
      "respond_to?", "inherited", "included", "extended", "prepended", "append_features", "prepend_features", "extend_object", "method_added",
      "singleton_method_added", "const_added", "const_missing", "to_str", "to_ary", "to_a", "to_proc", "to_hash", "to_h", "to_int", "to_i", "to_f", "to_r", "to_c",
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
  // attr_value_dead's question: a visibility call reads its argument (for a def's name it only gives it back), and an alias
  // or an undef, which reads no register, is passed over
  bool attr_value = false;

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
    if (attr_value && (in.op == mrb::OP_ALIAS || in.op == mrb::OP_UNDEF)) return dead_after(irep, insns, k + 1, a, depth + 1);
    if (in.op == mrb::OP_STOP && &irep == root) return true;
    // `private def x`: the visibility call takes the def's name without calling it, and gives it back
    if (!attr_value && in.op == mrb::OP_SSEND && in.args.at(0) + 1 == a && (in.args.at(2) & 0xff) == 1) {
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
    const std::vector<mrb::Insn> &pins = decode_lowered(parent);
    const std::size_t e = up->second.second;
    return dead_after(parent, pins, e + 1, pins[e].args.at(0), depth + 1);
  }

  void walk(const mrb::Irep &irep) {
    for (const mrb::Irep &child : irep.reps) walk(child);
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    for (std::size_t i = 0; i < insns.size(); ++i)
      if (insns[i].op == mrb::OP_EXEC) exec_of[&child_at(irep, insns[i].args.at(1), insns[i].pc)] = {&irep, i};
  }

  void scan(const mrb::Irep &irep) {
    Body &b = bodies[&irep];
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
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

// An attr_* call's value is CRuby's Array of the names it defines, which costs an allocation: the lowering builds it only
// where the value may be read (`private attr_reader :a`), by Scan::dead_after's walk with a visibility call counted as a
// read. No root (a pass over a scratch world): read.
bool attr_value_dead(const mrb::Irep *root, const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t i) {
  static prune::Scan scan;
  if (root == nullptr) return false;
  if (scan.root != root) {
    scan = prune::Scan();
    scan.root = root;
    scan.attr_value = true;
    scan.walk(*root);
  }
  return scan.dead_after(irep, insns, i + 1, insns[i].args.at(0));
}

// The method bodies --prune-uncalled leaves out (PRUNE_UNCALLED), or none, with the reason on stderr, when that is unsound.
// CORE_REDEF (LowerOptions::refuse_core_redef, --refuse-core-redef): the build refuses a program
// that defines again a method the core already has. The redefinitions seen, as "Class#name":
//   - a `def` (or a define_method of a literal name, static_dm_body) directly in the body of a reopened core class or module, of a
//     name that class answers in CRuby: the classes of mrbbc_core_shapes.inc (their public methods and initialize, the inherited
//     ones of Comparable and Enumerable included), the exception classes of the core (Exception's methods), Numeric, Comparable
//     and Enumerable (their own), and Object, Kernel and BasicObject (mrbbc_object_names.inc: every object's methods, the private
//     functions of Kernel included);
//   - an `alias` or an alias_method of two literal names there whose new name is such a method;
//   - an attr_reader, attr_writer or attr_accessor of literal names there that makes such a method.
// A `def` or an `alias` of the main program is not one, though it is a method of Object: it reopens nothing, and the names of
// Kernel's functions (test, load, select, open, format) are ordinary names of a program's own methods.
// The scope is the class body's own (Shared::lexical is exactly the core name): `module M; class Array` is M::Array, another
// class, and a subclass (`class Stack < Array`) overrides, which is no redefinition. A name the class does not answer
// (Array#second) is a new method. The runtime's own Ruby sources (the closed world prelude and the others next to mrbrt.c) are
// the core, written in Ruby: a body whose file the DBG table places under tests/mrbbc/runtime/ is not looked at.
// Not seen (left to the rules that were there: core_methods_changed, iter_core_overridden, the receiver tests): a singleton
// method of a core class (def self.name, class << self), define_method, alias_method and attr_* of a computed name, attr, a mixin into a
// core class (include, prepend, extend, refine), class_eval and instance_eval blocks, remove_method and undef.
const std::set<std::string> *core_redef_names(const std::string &scope) {
  static const std::map<std::string, std::set<std::string>> table = [] {
    std::map<std::string, std::set<std::string>> all;
    for (const auto &cls : core_shapes) {
      for (const char *const *p = cls.shapes; *p != nullptr; p += 2) all[cls.cls].insert(p[0]);
    }
    // (ruby --disable-gems -e 'p Comparable.instance_methods(false), Enumerable.instance_methods(false),
    //  Numeric.public_instance_methods - Object.public_instance_methods', CRuby 4.0)
    all["Comparable"] = {"<", "<=", "==", ">", ">=", "between?", "clamp"};
    all["Enumerable"] = {
        "all?", "any?", "chain", "chunk", "chunk_while", "collect", "collect_concat", "compact", "count", "cycle",
        "detect", "drop", "drop_while", "each_cons", "each_entry", "each_slice", "each_with_index", "each_with_object", "entries",
        "filter", "filter_map", "find", "find_all", "find_index", "first", "flat_map", "grep", "grep_v", "group_by", "include?",
        "inject", "lazy", "map", "max", "max_by", "member?", "min", "min_by", "minmax", "minmax_by",
        "none?", "one?", "partition", "reduce", "reject", "reverse_each", "select", "slice_after", "slice_before", "slice_when",
        "sort", "sort_by", "sum", "take", "take_while", "tally", "to_a", "to_h", "to_set", "uniq", "zip"};
    all["Numeric"] = {
        "%", "+@", "-@", "<", "<=", ">", ">=", "abs", "abs2", "angle",
        "arg", "between?", "ceil", "clamp", "coerce", "conj", "conjugate", "denominator", "div", "divmod",
        "fdiv", "finite?", "floor", "i", "imag", "imaginary", "infinite?", "integer?", "magnitude", "modulo",
        "negative?", "nonzero?", "numerator", "phase", "polar", "positive?", "quo", "real", "real?", "rect",
        "rectangular", "remainder", "round", "step", "to_c", "to_int", "truncate", "zero?"};
    for (const char *e : {"ScriptError", "LoadError", "NotImplementedError", "SyntaxError", "StandardError", "ArgumentError",
                          "EncodingError", "FiberError", "IOError", "EOFError", "IndexError", "LocalJumpError", "RangeError",
                          "FloatDomainError", "RegexpError", "RuntimeError", "ThreadError", "TypeError", "ZeroDivisionError",
                          "NoMemoryError", "SecurityError", "SignalException", "Interrupt", "SystemStackError"})
      all[e] = all["Exception"];
    return all;
  }();
  const auto it = table.find(scope);
  return it == table.end() ? nullptr : &it->second;
}
bool core_redef_name(const std::string &scope, const std::string &name) {
  if (scope == "Object" || scope == "Kernel" || scope == "BasicObject") return mruby_object_method_name(name);
  const std::set<std::string> *names = core_redef_names(scope);
  return names != nullptr && names->count(name) != 0;
}
bool redef_core_scope(const std::string &scope) {
  return scope == "Object" || scope == "Kernel" || scope == "BasicObject" || core_redef_names(scope) != nullptr;
}
// the file of a body by the DBG table ("" without one)
std::string body_file(const Shared &sh, const mrb::Irep &irep) {
  if (!irep.has_dbg || irep.dbg_files.empty() || sh.dbg_filenames == nullptr) return std::string();
  const std::uint16_t idx = irep.dbg_files.front().name_idx;
  return idx < sh.dbg_filenames->size() ? (*sh.dbg_filenames)[idx] : std::string();
}
// The redefinitions of the program, each once, in the order of the bodies.
std::vector<std::string> core_redefinitions(const Shared &sh) {
  std::vector<std::string> found;
  std::set<std::string> seen;
  auto runtime_source = [&](const mrb::Irep &irep) { return body_file(sh, irep).find("tests/mrbbc/runtime/") != std::string::npos; };
  auto note = [&](const mrb::Irep &at, const std::string &scope, const std::string &name) {
    if (!core_redef_name(scope, name) || runtime_source(at)) return;
    const std::string what = scope + "#" + name;
    if (seen.insert(what).second) found.push_back(what);
  };
  auto scope_of = [&](const mrb::Irep *b) {
    const auto lx = sh.lexical.find(b);
    return lx == sh.lexical.end() ? std::string() : lx->second;
  };
  // (in the order of the method numbers: the order of the program)
  for (const mrb::Irep *body : sh.methods) {
    if (body == nullptr) continue;
    const auto mn = sh.method_names.find(body);
    if (mn == sh.method_names.end() || sh.singleton_bodies.count(body) != 0) continue;
    if (sh.instance_defs.count(body) == 0) continue;
    const std::string scope = scope_of(body);
    if (!scope.empty()) note(*body, scope, mn->second);
  }
  auto body_calls = [&](const mrb::Irep &irep, const std::string &scope) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      std::string fresh, old;
      if (in.op == mrb::OP_ALIAS && in.args.size() >= 2) note(irep, scope, sym_at(irep, in.args[0], in.pc));
      else if (in.op == mrb::OP_SSEND && in.args.size() >= 3 && in.args[2] == 2 && sh.defined.count("alias_method") == 0 &&
               alias_method_names(irep, insns, i, fresh, old))
        note(irep, scope, fresh);
      else if (in.op == mrb::OP_SSEND) {
        const std::string call = attr_call_name(irep, insns, i);
        if (call.empty() || sh.defined.count(call) != 0) continue;
        for (const std::string &attr : attr_names(irep, insns, i)) {
          if (call != "attr_writer") note(irep, scope, attr);
          if (call != "attr_reader") note(irep, scope, attr + "=");
        }
      }
    }
  };
  for (const mrb::Irep *k : sh.classes) {
    if (k == nullptr || sh.sclass_bodies.count(k) != 0 || sh.sclass_self.count(k) != 0) continue;
    const std::string scope = scope_of(k);
    if (!scope.empty()) body_calls(*k, scope);
  }
  return found;
}
// A redefinition the runtime would not honor (the scan's unsupported) is refused, never lowered to something else.
void redef_unsupported_refuse() {
  if (!g_redef.unsupported.empty()) throw Refused("refused: " + g_redef.unsupported);
}
void core_redef_refuse(const Shared &sh) {
  const std::vector<std::string> found = core_redefinitions(sh);
  if (found.empty()) return;
  std::string list;
  for (std::size_t i = 0; i < found.size() && i < 8; ++i) list += (i == 0 ? "" : ", ") + found[i];
  if (found.size() > 8) list += " and " + std::to_string(found.size() - 8) + " more";
  throw Refused("refused: the closed world refuses the redefinition of a core method: " + list +
                " (the core already has " + (found.size() == 1 ? "it" : "them") +
                "; --refuse-core-redef refuses it)");
}

std::set<const mrb::Irep *> prune_uncalled_bodies(const mrb::Module &module, const LowerOptions &options) {
  prune::Scan scan;
  scan.root = &module.root();
  scan.walk(module.root());
  scan.scan(module.root());
  std::set<std::string> live(prune::implicit_call_names().begin(), prune::implicit_call_names().end());
  live.insert(options.native_methods.begin(), options.native_methods.end());
  live.insert(options.keep_names.begin(), options.keep_names.end());
  live.insert(options.i64_exports.begin(), options.i64_exports.end());
  for (const auto &entry : options.entry_points) {
    const auto start = entry.find('#') + 1;
    live.insert(entry.substr(start, entry.find('/', start) - start));
  }
  std::set<const mrb::Irep *> reached;
  std::map<std::string, std::vector<const mrb::Irep *>> waiting;  // a name not live yet -> the bodies its defs give
  std::vector<const mrb::Irep *> work{&module.root()};
  std::function<void(const std::string &)> name_live = [&](const std::string &name) {
    if (!live.insert(name).second) return;
    // (a super or an alias of a core method reaches its __super__ method, core_super_aliases)
    std::string word = name;
    for (const auto &op : kCoreOperators)
      if (name == op.first) word = op.second;
    if (name.rfind("__super__", 0) != 0) name_live("__super__" + word);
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
  walk(module.root());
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
    for (const mrb::Insn &in : decode_lowered(irep)) {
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
  walk(module.root());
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

// --world-methods=FILE (tools/world/world_methods.rb writes it): "M owner singleton name" (a method the world defines),
// "A owner ancestor" (the instance ancestors of a class, the class itself first) and "S owner ancestor" (its singleton ancestors).
// A "not defined by the program" refusal gets a note: the world defines its name along the chain of its body's owner, by the
// measurement's rule. A method or block self-calls through its owner's instance chain; a class body runs with self = its class,
// so its chain is the singleton chain (class methods, and the instance methods of the modules it extends).
void annotate_world_refusals(const std::string &path, const std::vector<std::string> &owner_rows, std::vector<std::string> &out) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot read --world-methods file: " + path);
  std::set<std::string> defined;  // owner, singleton flag, name: tab separated
  std::map<std::string, std::vector<std::string>> instance_chain, singleton_chain;
  for (std::string line; std::getline(in, line);) {
    std::vector<std::string> f;
    std::istringstream row(line);
    for (std::string field; std::getline(row, field, '\t');) f.push_back(field);
    if (f.size() == 4 && f[0] == "M") defined.insert(f[1] + "\t" + f[2] + "\t" + f[3]);
    else if (f.size() == 3 && f[0] == "A") instance_chain[f[1]].push_back(f[2]);
    else if (f.size() == 3 && f[0] == "S") singleton_chain[f[1]].push_back(f[2]);
  }
  // the owner of each body id ("mrb_m12", "mrb_k3", "mrb_b7") from the owner report, with the census's "|" written as "::"
  std::map<std::string, std::string> owner_of;
  for (const std::string &row : owner_rows) {
    const std::size_t space = row.find(' '), at = row.find(" owner="), end = row.find(" super=");
    if (space == std::string::npos || at == std::string::npos || end == std::string::npos) continue;
    std::string owner = row.substr(at + 7, end - at - 7);
    for (std::size_t p = owner.find('|'); p != std::string::npos; p = owner.find('|', p + 2)) owner.replace(p, 1, "::");
    owner_of[row.substr(0, space)] = owner;
  }
  for (std::string &text : out) {
    if (text.find("is not defined by the program") == std::string::npos) continue;
    const std::string id = text.substr(0, text.find_first_of(": "));
    const std::size_t q1 = text.find("method '");
    const std::size_t q2 = q1 == std::string::npos ? std::string::npos : text.find('\'', q1 + 8);
    const auto owner = owner_of.find(id);
    if (q2 == std::string::npos || owner == owner_of.end()) continue;
    const std::string name = text.substr(q1 + 8, q2 - q1 - 8);
    const bool class_body = id.compare(0, 5, "mrb_k") == 0;
    std::vector<std::string> chain = class_body ? singleton_chain[owner->second] : instance_chain[owner->second];
    if (chain.empty()) chain.push_back(owner->second);
    std::string where;
    for (const std::string &c : chain) {
      if (class_body ? (defined.count(c + "\t1\t" + name) != 0 || defined.count(c + "\t0\t" + name) != 0)
                     : defined.count(c + "\t0\t" + name) != 0) {
        where = c;
        break;
      }
    }
    text += where.empty() ? " [world: not defined along the owner's chain]" : " [world: defined by " + where + "]";
  }
}

std::vector<std::string> report_refusals(const mrb::Module &module, const LowerOptions &options, std::size_t *functions,
                                         std::vector<std::string> *owners) {
  if (options.value_bytes != 16 && options.value_bytes != 8 && options.value_bytes != 4) {
    throw std::runtime_error("the value layout is 16, 8 or 4 bytes");
  }
  if (options.pointer_bytes != 8 && options.pointer_bytes != 4) throw std::runtime_error("the pointer size is 8 or 4 bytes");
  g_value_bytes = options.value_bytes;
  g_pointer_bytes = options.pointer_bytes;
  g_no_ic = options.no_ic;
  g_call_error_bytes = options.call_error_bytes;
  g_max_depth = options.max_depth;
  g_gc_split = options.gc_split;
  g_rc_counts = options.rc_counts;
  g_rc_heap = options.rc_counts || options.rc_heap_counts;
  g_live_roots = options.live_roots;
  g_frame_dead = options.frame_dead;
  g_slow_rare = options.slow_rare;
  g_accessor_cell = options.accessor_cell;
  g_ver_loops = options.ver_loops;
  g_vec_loops = options.vec_loops;
  g_ver_regions = options.ver_regions;
  g_ver_kernel = options.ver_kernel;
  g_ver_hoist = options.ver_hoist;
  g_shared_dispatch = options.shared_dispatch;
  g_direct_static_sends = options.direct_static_sends;
  g_call_facts = options.call_facts;
  g_type_flow = options.type_flow;
  g_array_elems = options.array_elems;
  g_struct_flow = options.struct_flow;
  g_row_dispatch = options.row_dispatch;
  g_fast_entry = options.fast_entry;
  g_fe_calls = !options.world_enter;
  g_fe_fns.clear();
  g_fe_open.clear();
  g_fe_writes.clear();
  g_fe_args.clear();
  g_fe_text.clear();
  g_static_dyn_sends = options.static_dynamic_sends;
  g_send_guard = options.send_guard;
  g_literal_respond_to = options.literal_respond_to;
  g_enumerable_mixin = options.enumerable_mixin;
  g_private_names = options.private_names;
  g_typed_natives = &options.typed_natives;
  g_untyped_natives = &options.untyped_natives;
  g_module_natives = &options.module_natives;
  g_direct_sites.clear();
  g_verified_sites.clear();
  g_no_flt_inline = options.no_flt_inline;
  g_flonum = options.value_bytes == 8 && !options.no_flonum;
  g_isa_inline = !options.no_isa_inline;
  g_iter_range_step = !options.no_iter_range_step;
  g_iter_range_temp = !options.no_iter_range_temp;
  g_core_consts = !options.no_core_consts;
  g_const_narrow = !options.no_const_narrow;
  g_core_first = !options.no_core_first;
  g_case_guard = !options.no_case_guard;
  g_no_core_natives = options.no_core_natives;
  g_core_first_natives.clear();
  g_top_direct = !options.no_top_direct;
  g_enter_inline = !options.no_enter_inline;
  g_send_ic_inline = !options.no_send_ic_inline;
  g_attr_site = !options.no_attr_site;
  g_attr_clear = !options.no_attr_clear;
  g_fe_self_site = !options.no_fe_self_site;
  g_fe_last_write = !options.no_fe_last_write;
  g_attr_self_site = !options.no_attr_self_site;
  g_num_short = !options.no_num_short;
  g_flt_round = !options.no_flt_round;
  g_flow_core_results = !options.no_flow_core_results;
  g_check_core_results = options.check_core_results;
  g_unpack_kinds = !options.no_unpack_kinds;
  g_unpack1_kinds = !options.no_unpack1_kinds;
  g_int_iter_drop = !options.no_int_iter_drop;
  g_array_new = !options.no_array_new;
  g_init_free_blocks = !options.no_init_free_blocks;
  g_flow_map_sites = !options.no_flow_map_sites;
  g_flow_iter_params = !options.no_flow_iter_params;
  g_flow_int_ops = !options.no_flow_int_ops;
  g_flow_nil_arith = !options.no_flow_nil_arith;
  g_inline_calls = !options.no_inline_calls;
  g_jump_thread = options.jump_thread;
  g_kw_rebuild_elide = options.kw_rebuild_elide;
  g_cmp_direct = options.cmp_direct && !g_compact;
  g_rt_direct = !options.no_rt_direct;
  g_frame_reuse = !options.no_frame_reuse;
  g_blk_rec_dyn = !options.no_blk_rec_dyn;
  g_blk_rec_wide = !options.no_blk_rec_wide;
  g_kw_rec = !options.no_kw_rec;
  g_thread_state = options.thread_state;
  g_no_mul_inline = options.no_mul_inline;
  g_sym_ids = options.sym_ids && !options.module_mode;
  g_strip_symtab = options.strip_symtab && !options.module_mode;
  g_no_sym_names = options.no_sym_names && !options.module_mode;
  g_ivar_slot_hints = options.ivar_slot_hints;
  g_ivar_direct = !options.no_ivar_direct;
  g_accessor_slot_hints = !options.no_accessor_slot_hints;
  g_def_rows3 = options.def_rows3;
  g_def_rom = !options.no_def_rom;
  g_const_rom = !options.no_const_rom;
  set_module_options(options);
  std::vector<std::string> out;
  struct Reset {
    ~Reset() { g_report = nullptr; }
  } reset;
  DecodeCacheGuard decode_cache_guard;
  redef_scan(module, g_module_mode);  // CORE_REDEF_LOWER
  const bool timing = std::getenv("MRBBC_TIMING") != nullptr;
  auto t_prev = std::chrono::steady_clock::now();
  auto mark = [&](const char *phase) {
    if (!timing) return;
    const auto now = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - t_prev).count();
    std::fprintf(stderr, "timing: %-26s %6lld ms\n", phase, static_cast<long long>(ms));
    t_prev = now;
  };
  g_report = &out;
  Shared sh;
  load_world(sh, options);
  sh.dbg_filenames = &module.dbg_filenames;
  sh.native_names.insert(options.native_methods.begin(), options.native_methods.end());
  sh.native_owners.insert(options.native_owners.begin(), options.native_owners.end());
  sh.keep_names.insert(options.keep_names.begin(), options.keep_names.end());
  for (const TypedNative &t : options.typed_natives) sh.native_names.insert(t.method);  // a typed native is a native method
  for (const UntypedNative &u : options.untyped_natives) sh.native_names.insert(u.method);  // and an untyped one
  for (const ModuleNative &m : options.module_natives) sh.native_names.insert(m.method);
  if (g_module_mode) sh.native_names.insert("initialize");  // an earlier or later module's initialize is looked up too
  if (options.prune_uncalled) sh.pruned = prune_uncalled_bodies(module, options);
  setup_gems(sh, module, options);
  sh.scope_bodies = !g_module_mode && names_anywhere(module.root(), "remove_const");
  collect(sh, module.root(), Kind::Main, true, true, nullptr);
  populate_block_ireps(sh);
  after_collect(sh);
  if (!g_module_mode && options.refuse_core_redef) {  // CORE_REDEF
    try {
      core_redef_refuse(sh);
    } catch (const Refused &r) {
      refuse_or_record("mrb_irep_0", "", r.what());
    }
  }
  try {
    redef_unsupported_refuse();
  } catch (const Refused &r) {
    refuse_or_record("mrb_irep_0", "", r.what());
  }
  core_super_aliases(sh);
  collect_define_methods(sh);
  prune_singleton_pairs(sh);
  hint_const_attr_names(sh);
  sh.static_mixins = options.static_mixins;
  mark("collect");
  const_scope_prepare(sh, module.root());
  mark("const_scope_prepare");
  block_self_prepare(sh, module.root());
  mark("block_self_prepare");
  if (options.direct_static_sends) direct_static_prepare(sh, module.root());
  else shape_proof_prepare(module.root());
  mark("direct_static_prepare");
  type_class_prepare(sh, module.root());
  mark("type_class_prepare");
  ivar_layout_prepare(sh, module.root());
  mark("ivar_layout_prepare");
  std::vector<std::string> owner_rows;
  std::vector<std::string> *owner_out = owners != nullptr ? owners : (options.world_methods.empty() ? nullptr : &owner_rows);
  if (owner_out != nullptr) {
    // one line per method body: "mrb_m<id> method <name> owner=<cref or main> super=<superclass or - or ?>"; sorted, as the
    // bodies are keyed by address. The id is the function name of the body's refusals (mrb_m<id>).
    for (const auto &[body, name] : sh.method_names) {
      std::string owner = "main", super = "-";
      const std::string id = sh.method_ids.count(body) != 0 ? "mrb_m" + std::to_string(sh.method_ids.at(body)) : "-";
      const auto cls = sh.method_class.find(body);
      if (cls != sh.method_class.end()) {
        const auto scope = sh.lexical.find(cls->second);
        owner = scope == sh.lexical.end() || scope->second.empty() ? "(top)" : scope->second;
        const auto sup = sh.class_super.find(cls->second);
        if (sup != sh.class_super.end()) super = sup->second.empty() ? "(none)" : sup->second;
      }
      owner_out->push_back(id + " method " + name + " owner=" + owner + " super=" + super);
    }
    // a class body (mrb_k<number>) is run with self = its class, so its owner is its own cref; a block (mrb_b<number>) runs with
    // self of the method it is made in (its owner), or main when it is made at the top level
    auto owner_of_class = [&](const mrb::Irep *cls_body, std::string &super) {
      const auto scope = sh.lexical.find(cls_body);
      const auto sup = sh.class_super.find(cls_body);
      super = sup == sh.class_super.end() ? "-" : (sup->second.empty() ? "(none)" : sup->second);
      return scope == sh.lexical.end() || scope->second.empty() ? std::string("(top)") : scope->second;
    };
    for (const auto &[body, number] : sh.class_ids) {
      std::string super;
      const std::string owner = owner_of_class(body, super);
      owner_out->push_back("mrb_k" + std::to_string(number) + " class owner=" + owner + " super=" + super);
    }
    for (const auto &[body, number] : sh.block_ids) {
      std::string owner = "main", super = "-";
      const auto made_in = sh.block_method.find(body);
      if (made_in != sh.block_method.end()) {
        const auto cls = sh.method_class.find(made_in->second);
        if (cls != sh.method_class.end()) owner = owner_of_class(cls->second, super);
      }
      owner_out->push_back("mrb_b" + std::to_string(number) + " block owner=" + owner + " super=" + super);
    }
    std::sort(owner_out->begin(), owner_out->end());
  }
  // a body whose scan stops (a malformed operand past a refused instruction) is reported and the next body goes on
  auto scan = [&](const mrb::Irep &irep, const std::string &fname, Kind kind) {
    try {
      lower_irep(sh, irep, fname, kind);
    } catch (const std::runtime_error &e) {
      out.push_back(fname + ": stopped: " + e.what());
    }
  };
  scan(module.root(), "mrb_irep_0", Kind::Main);
  mark("scan_main");
  for (std::size_t m = 0; m < sh.methods.size(); ++m) {
    if (sh.methods[m] != nullptr && sh.pruned.count(sh.methods[m]) == 0)
      scan(*sh.methods[m], "mrb_m" + std::to_string(g_method_base + static_cast<int>(m)), Kind::Method);  // an accessor has no body
  }
  mark("scan_methods");
  for (std::size_t k = 0; k < sh.classes.size(); ++k) scan(*sh.classes[k], "mrb_k" + std::to_string(k), Kind::Class);
  mark("scan_classes");
  for (std::size_t b = 0; b < sh.blocks.size(); ++b) scan(*sh.blocks[b], "mrb_b" + std::to_string(g_block_base + static_cast<int>(b)), Kind::Block);
  mark("scan_blocks");
  if (!options.world_methods.empty()) annotate_world_refusals(options.world_methods, owners != nullptr ? *owners : owner_rows, out);
  if (functions != nullptr) *functions = 1 + sh.methods.size() + sh.classes.size() + sh.blocks.size();
  return out;
}

// --report-facts: the receiver facts of every send in the program, one line each ("label pc NAME recv KIND"), from the same
// analysis the lowering uses (type_facts after type_class_prepare). A test of the facts reads these lines.
void name_methods(Shared &sh);
std::vector<std::string> report_facts(const mrb::Module &module, const LowerOptions &options) {
  if (options.value_bytes != 16 && options.value_bytes != 8 && options.value_bytes != 4) {
    throw std::runtime_error("the value layout is 16, 8 or 4 bytes");
  }
  if (options.pointer_bytes != 8 && options.pointer_bytes != 4) throw std::runtime_error("the pointer size is 8 or 4 bytes");
  g_value_bytes = options.value_bytes;
  g_pointer_bytes = options.pointer_bytes;
  g_direct_static_sends = options.direct_static_sends;
  g_call_facts = options.call_facts;
  g_type_flow = options.type_flow;
  g_array_elems = options.array_elems;
  g_flow_core_results = !options.no_flow_core_results;
  g_check_core_results = options.check_core_results;
  g_struct_flow = options.struct_flow;
  g_row_dispatch = options.row_dispatch;
  g_unpack_kinds = !options.no_unpack_kinds;
  g_unpack1_kinds = !options.no_unpack1_kinds;
  g_int_iter_drop = !options.no_int_iter_drop;
  g_array_new = !options.no_array_new;
  g_init_free_blocks = !options.no_init_free_blocks;
  g_flow_map_sites = !options.no_flow_map_sites;
  g_flow_iter_params = !options.no_flow_iter_params;
  g_flow_int_ops = !options.no_flow_int_ops;
  g_flow_nil_arith = !options.no_flow_nil_arith;
  g_fast_entry = options.fast_entry;
  g_fe_calls = !options.world_enter;
  g_fe_fns.clear();
  g_fe_open.clear();
  g_fe_writes.clear();
  g_fe_args.clear();
  g_fe_text.clear();
  g_static_dyn_sends = options.static_dynamic_sends;
  g_send_guard = options.send_guard;
  g_literal_respond_to = options.literal_respond_to;
  g_enumerable_mixin = options.enumerable_mixin;
  g_private_names = options.private_names;
  g_typed_natives = &options.typed_natives;
  g_untyped_natives = &options.untyped_natives;
  g_module_natives = &options.module_natives;
  g_direct_sites.clear();
  g_verified_sites.clear();
  g_no_flt_inline = options.no_flt_inline;
  g_flonum = options.value_bytes == 8 && !options.no_flonum;
  g_isa_inline = !options.no_isa_inline;
  g_iter_range_step = !options.no_iter_range_step;
  g_iter_range_temp = !options.no_iter_range_temp;
  g_core_consts = !options.no_core_consts;
  g_const_narrow = !options.no_const_narrow;
  g_core_first = !options.no_core_first;
  g_case_guard = !options.no_case_guard;
  g_no_core_natives = options.no_core_natives;
  g_core_first_natives.clear();
  g_top_direct = !options.no_top_direct;
  g_sym_ids = options.sym_ids && !options.module_mode;
  g_strip_symtab = options.strip_symtab && !options.module_mode;
  g_no_sym_names = options.no_sym_names && !options.module_mode;
  g_ivar_slot_hints = options.ivar_slot_hints;
  g_ivar_direct = !options.no_ivar_direct;
  g_accessor_slot_hints = !options.no_accessor_slot_hints;
  g_def_rows3 = options.def_rows3;
  g_def_rom = !options.no_def_rom;
  g_const_rom = !options.no_const_rom;
  set_module_options(options);
  DecodeCacheGuard decode_cache_guard;
  redef_scan(module, g_module_mode);  // CORE_REDEF_LOWER
  Shared sh;
  load_world(sh, options);
  sh.dbg_filenames = &module.dbg_filenames;
  sh.native_names.insert(options.native_methods.begin(), options.native_methods.end());
  sh.native_owners.insert(options.native_owners.begin(), options.native_owners.end());
  sh.keep_names.insert(options.keep_names.begin(), options.keep_names.end());
  for (const TypedNative &t : options.typed_natives) sh.native_names.insert(t.method);  // a typed native is a native method
  for (const UntypedNative &u : options.untyped_natives) sh.native_names.insert(u.method);  // and an untyped one
  for (const ModuleNative &m : options.module_natives) sh.native_names.insert(m.method);
  if (g_module_mode) sh.native_names.insert("initialize");
  if (options.prune_uncalled) sh.pruned = prune_uncalled_bodies(module, options);
  setup_gems(sh, module, options);
  sh.scope_bodies = !g_module_mode && names_anywhere(module.root(), "remove_const");
  collect(sh, module.root(), Kind::Main, true, true, nullptr);
  after_collect(sh);
  core_super_aliases(sh);
  collect_define_methods(sh);
  prune_singleton_pairs(sh);
  hint_const_attr_names(sh);
  sh.static_mixins = options.static_mixins;
  const_scope_prepare(sh, module.root());
  block_self_prepare(sh, module.root());
  if (options.direct_static_sends) direct_static_prepare(sh, module.root());
  else shape_proof_prepare(module.root());
  type_class_prepare(sh, module.root());
  g_binding = SendBinding{};
  singleton_walk(module.root(), "", false);
  ivar_layout_prepare(sh, module.root());
  name_methods(sh);
  if (options.call_facts) call_facts_prepare(sh, module.root());
  class_pools_prepare(sh, module.root());
  type_flow_prepare(sh, module.root(), options);
  bool no_complex = false;
  if (sh.gems != nullptr) {
    for (const std::string &h : sh.gems->hidden_classes()) no_complex = no_complex || h == "Complex";
  }
  auto kind_name = [](int k) -> std::string {
    switch (k) {
      case kTyNone: return "none";
      case kTyInt: return "int";
      case kTySmall: return "small";
      case kTyFlt: return "flt";
      case kTyBool: return "bool";
      case kTyArr: return "exact:Array";
      case kTyStr: return "exact:String";
      case kTyHsh: return "exact:Hash";
      case kTyRng: return "exact:Range";
      default: break;
    }
    if (ty_is_arrs(k)) return arrs_is_hash(k) ? "site:Hash" : "site:Array";
    if (ty_is_inst_x(k)) return std::string("instx:") + g_fact_classes.at(static_cast<std::size_t>(inst_x_id(k)));
    if (ty_is_mod(k)) return std::string("mod:") + g_fact_classes.at(static_cast<std::size_t>(k - kTyModBase));
    const int id = ty_is_inst(k) ? (k - kTyObj) / 2 : (k - kTyObj - 1) / 2;
    return std::string(ty_is_inst(k) ? "inst:" : "cls:") + g_fact_classes.at(static_cast<std::size_t>(id));
  };
  std::vector<std::string> out;
  std::function<void(const mrb::Irep &, const std::string &)> walk = [&](const mrb::Irep &irep, const std::string &label) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    const TypeFacts tf = type_facts(irep, insns, no_complex, nullptr, nullptr);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (in.op != mrb::OP_SEND && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SENDB && in.op != mrb::OP_SSEND &&
          in.op != mrb::OP_SSEND0 && in.op != mrb::OP_SSENDB) {
        continue;
      }
      // an SSEND's receiver is self (R0): its codegen loads no register for it
      const bool self_send = in.op == mrb::OP_SSEND || in.op == mrb::OP_SSEND0 || in.op == mrb::OP_SSENDB;
      const auto it = tf[i].find(self_send ? 0u : in.args[0]);
      const int k = it == tf[i].end() ? static_cast<int>(kTyNone) : it->second;
      out.push_back(label + " pc " + std::to_string(in.pc) + " " + sym_at(irep, in.args[1], in.pc) + " recv " + kind_name(k));
      const int fold = freeze_fold_answer(sh, irep, in, tf[i]);
      if (fold >= 0) out.push_back(label + " pc " + std::to_string(in.pc) + " fold " + (fold != 0 ? "true" : "false"));
    }
    for (std::size_t r = 0; r < irep.reps.size(); ++r) {
      const auto mn = sh.method_names.find(&irep.reps[r]);
      walk(irep.reps[r], label + "/" + (mn == sh.method_names.end() ? std::to_string(r) : mn->second));
    }
  };
  walk(module.root(), "main");
  return out;
}

namespace {

// sym_arg's markers as indexes into mrbbc_symtab, the most used name first, the table itself, and the call that hands it to
// the runtime ahead of mrb_irep_0's code (every other function of the module runs after it).
// Every name the module emits as a literal (sh.symbols, a map so sorted as strcmp sorts) is the table
// mrbbc_static_names, which the runtime's check bsearches (mrbbc_static_names_init, called first thing in mrb_irep_0).
// --static-mixins: the runtime refuses a computed send of include, extend or prepend, which the direct binding rules out
void forbid_dynamic_mixins(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) throw std::runtime_error("--static-mixins: the module has no mrb_irep_0");
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  text.insert(body, "  (eval (call void &\"mrbbc_static_mixins\"))\n");
}

// --no-core-natives: the runtime refuses a native method of these names on a core value's class
void check_core_natives(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) throw std::runtime_error("--no-core-natives: the module has no mrb_irep_0");
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  std::string calls;
  for (const std::string &name : g_core_first_natives)
    calls += "  (eval (call void &\"mrbbc_core_first_name\" @\"" + symbol_data(sh, name) + "\"))\n";
  text.insert(body, calls);
}

// NATIVE_WRAPPER for C++-defined gem classes (mrb_define_class, no Ruby OP_CLASS): look up each class word once at the
// start of mrb_irep_0 (after gem registration, before Ruby code runs).
void init_native_class_words(Shared &sh) {
  if (g_binding.native_cells.empty()) return;
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  std::string calls;
  for (const std::string &cls : g_binding.native_cells) {
    const auto it = g_binding.cells.find(cls);
    if (it == g_binding.cells.end()) continue;
    const std::string p = "%_ncw" + std::to_string(it->second);
    calls += "  (let " + p + " (ptr long) (offset @\"mrbbc_clsw\" " + std::to_string(it->second * g_pointer_bytes) + "))\n";
    calls += "  (eval (call void &\"mrbbc_cls_word_init\" " + p + " @\"" + symbol_data(sh, cls) + "\"))\n";
  }
  text.insert(body, calls);
}

// A program that calls ObjectSpace.each_object: the runtime's walk needs every object listed (under MMTk only the ones its
// sweep frees something of are), so mrb_irep_0 says so before it allocates.
void list_all_objects(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) throw std::runtime_error("each_object: the module has no mrb_irep_0");
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  text.insert(body, "  (eval (call void &\"mrbbc_list_all_objects\"))\n");
}

// CORE_REDEF_LOWER: what the runtime has to know of the program's redefinitions of the core, first in mrb_irep_0.
void core_redef_runtime(Shared &sh) {
  if (g_redef.each_mask == 0 && g_redef.enum_names.empty()) return;
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  std::string calls;
  if (g_redef.each_mask != 0) calls += "  (eval (call void &\"mrbbc_redef_each\" (const int " + std::to_string(g_redef.each_mask) + ")))\n";
  if (!g_redef.enum_names.empty()) {
    std::string list = " ";
    for (const std::string &n : g_redef.enum_names) list += n + " ";
    calls += "  (eval (call void &\"mrbbc_redef_enum\" @\"" + symbol_data(sh, list) + "\"))\n";
  }
  text.insert(body, calls);
}

// A program that computes the name of an attr_* call (attr_send_site): the runtime gets the numbers of the run-time accessor bodies.
void dyn_attr_ids(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  text.insert(body, "  (eval (call void &\"mrbbc_dyn_attr_ids\" (const int " + std::to_string(sh.dyn_reader) + ") (const int " +
                        std::to_string(sh.dyn_writer) + ") @\"mrbbc_dyn_shadow\"))\n");
}

// A program that defines method_added, singleton_method_added, inherited or const_added: the runtime runs the hook after each definition, from the
// first one (mrbbc_def_hooks, mrbbc_inherit_hooks).
void definition_hooks(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  if (sh.def_hooks()) text.insert(body, "  (eval (call void &\"mrbbc_def_hooks\"))\n");
  if (sh.defined.count("inherited") != 0) text.insert(body, "  (eval (call void &\"mrbbc_inherit_hooks\"))\n");
  if (sh.defined.count("const_added") != 0) text.insert(body, "  (eval (call void &\"mrbbc_const_hooks\"))\n");
  if (sh.defined.count("__super__subclasses") != 0) text.insert(body, "  (eval (call void &\"mrbbc_alias_supers\"))\n");
  if (sh.um_plain) text.insert(body, "  (eval (call void &\"mrbbc_um_plain\"))\n");
}

// The nearest instruction before the call insns[idx] that sets R[reg] (literal_name's search), or null.
const mrb::Insn *operand_setter(const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  for (std::size_t j = idx; j-- > 0;) {
    const mrb::Insn &w = insns[j];
    if (!is_jump_op(w.op) && !ext_prefix(w) && !w.args.empty() && w.args[0] == reg) return &w;
  }
  return nullptr;
}

// Whether R[reg] at the call insns[idx] is the value of a def or of a declaration (`private def m`, `private attr_reader
// :a`): a name that call's own operands spell, not one the program computed.
bool declared_name(const mrb::Irep &irep, const std::vector<mrb::Insn> &insns, std::size_t idx, unsigned reg) {
  static const std::set<std::string> kDeclaring = {"attr",          "attr_reader", "attr_writer", "attr_accessor",
                                                   "define_method", "alias_method", "private",     "public",
                                                   "protected",     "module_function"};
  const mrb::Insn *w = operand_setter(insns, idx, reg);
  if (w == nullptr) return false;
  if (w->op == mrb::OP_DEF || w->op == mrb::OP_TDEF || w->op == mrb::OP_SDEF) return true;
  return is_send(w->op) && kDeclaring.count(sym_at(irep, w->args.at(1), w->pc)) != 0;
}

// The methods that look a method up by a name operand: the ones that test it (respond_to?, ...) and, in kChanging, the
// declarations that change it (their name operands: alias_method's is its second, define_method's its first, which
// replaces the def of that name).
const std::set<std::string> kTesting = {
    "respond_to?", "method_defined?", "public_method_defined?", "private_method_defined?", "protected_method_defined?",
    "instance_method", "public_instance_method", "method", "public_method"};
const std::set<std::string> kChanging = {"remove_method", "undef_method", "alias_method", "private", "public",
                                         "protected", "module_function", "private_class_method", "define_method"};

// The names a program gives a kTesting method (`alias can? respond_to?`, `alias_method :can?, :respond_to?`), added to
// `testing`: a call of one tests a name as the method's own does. False when such an alias has a computed name.
bool testing_aliases(const mrb::Irep &irep, std::set<std::string> &testing) {
  bool named = false;
  for (const std::string &sym : irep.syms) named = named || kTesting.count(sym) != 0;
  for (const mrb::Pool &p : irep.pool) named = named || (p.kind == mrb::Pool::Kind::Str && kTesting.count(p.s) != 0);
  if (named) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      std::string name, old;
      if (in.op == mrb::OP_ALIAS) {
        if (kTesting.count(sym_at(irep, in.args.at(1), in.pc)) != 0) testing.insert(sym_at(irep, in.args.at(0), in.pc));
      } else if (is_send(in.op) && in.op != mrb::OP_SEND0 && in.op != mrb::OP_SSEND0 && (in.args.at(2) & 0x0f) == 2 &&
                 sym_at(irep, in.args.at(1), in.pc) == "alias_method" &&
                 literal_name(irep, insns, i, in.args[0] + 2, old) && kTesting.count(old) != 0) {
        if (!literal_name(irep, insns, i, in.args[0] + 1, name)) return false;
        testing.insert(name);
      }
    }
  }
  for (const auto &child : irep.reps)
    if (!testing_aliases(child, testing)) return false;
  return true;
}

// Whether some call that looks a method up by name takes a name that is not a literal (literal_name, the rule a send's
// name follows). A call of a `testing` method (kTesting and its aliases) counts; so do a send of one by a literal name,
// whatever its operand, and `instance_method` of one, whose UnboundMethod is called with any name. A kChanging
// declaration counts, as a plain call or a literal send (call_shape), unless its name operands are literals or another
// declaration's value (declared_name).
// The literal operands go to `literals`: a String one is matched as a computed name is.
bool looks_up_computed_name(const mrb::Irep &irep, const std::set<std::string> &testing, std::set<std::string> &literals) {
  bool named = false;
  for (const std::string &sym : irep.syms) named = named || testing.count(sym) != 0 || kChanging.count(sym) != 0;
  for (const mrb::Pool &p : irep.pool)
    named = named || (p.kind == mrb::Pool::Kind::Str && (testing.count(p.s) != 0 || kChanging.count(p.s) != 0));
  if (named) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if (!is_send(in.op)) continue;
      // a kChanging call's literal operand: a String keeps its name (a Symbol literal's is kept as any Symbol value's is)
      const auto keep_string = [&](unsigned reg, const std::string &name) {
        const mrb::Insn *w = operand_setter(insns, i, reg);
        if (w != nullptr && (w->op == mrb::OP_STRING || w->op == mrb::OP_FSTRING)) literals.insert(name);
      };
      const std::string &call = sym_at(irep, in.args.at(1), in.pc);
      const unsigned n = in.op == mrb::OP_SEND0 || in.op == mrb::OP_SSEND0 ? 0 : (in.args.at(2) & 0x0f);
      const bool sends = call == "send" || call == "__send__" || call == "public_send";
      std::string lit;
      if (n == 0) continue;
      // (a literal send of a declaration is that declaration: call_shape)
      const CallShape cs = call_shape(irep, insns, i);
      if (kChanging.count(cs.name) != 0) {
        if (cs.n == 15) return true;
        for (unsigned k = cs.name == "alias_method" ? 2 : 1; k <= (cs.name == "define_method" ? 1 : cs.n); ++k) {
          if (literal_name(irep, insns, i, cs.base + k, lit)) keep_string(cs.base + k, lit);
          else if (!declared_name(irep, insns, i, cs.base + k)) return true;
        }
        continue;
      }
      if (!sends && testing.count(call) == 0) continue;
      if (n == 15 || !literal_name(irep, insns, i, in.args[0] + 1, lit)) {
        if (!sends && !(call == "respond_to?" && g_literal_respond_to)) return true;
      } else if (sends && testing.count(lit) != 0) {
        return true;
      } else if (!sends) {
        if ((call == "instance_method" || call == "public_instance_method") && testing.count(lit) != 0) return true;
        literals.insert(lit);
      }
    }
  }
  for (const auto &child : irep.reps)
    if (looks_up_computed_name(child, testing, literals)) return true;
  return false;
}

// --no-sym-names keeps no string for a name the program only defs: its symbol is an index. A program that can list its
// methods (a send or a symbol of one of these names in any irep; a send by a computed name of none is refused at run time)
// prints those symbols, and one that looks a method up by a computed name (looks_up_computed_name) matches a string
// against them, so its method names keep their strings (str_sym_names); a literal name so looked up keeps its own. Only
// strings are added: no binding reads their absence.
void keep_listed_method_names(Shared &sh, const mrb::Irep &root) {
  static const std::set<std::string> kListing = {
      "instance_methods", "public_instance_methods", "private_instance_methods", "protected_instance_methods",
      "methods", "public_methods", "private_methods", "protected_methods", "singleton_methods"};
  std::function<bool(const mrb::Irep &)> lists = [&](const mrb::Irep &irep) {
    for (const std::string &sym : irep.syms)
      if (kListing.count(sym) != 0) return true;
    for (const auto &child : irep.reps)
      if (lists(child)) return true;
    return false;
  };
  std::set<std::string> literals;
  std::set<std::string> testing = kTesting;
  const bool all = lists(root) || !testing_aliases(root, testing) || looks_up_computed_name(root, testing, literals);
  for (const auto &entry : sh.sym_ids) {
    const std::string &name = entry.first;
    if (sh.defined.count(name) == 0 && sh.methods_named.count(name) == 0) continue;
    if (!all && literals.count(name) == 0) continue;
    symbol_data(sh, name);
    sh.str_sym_names.insert(name);
  }
}

// The instance variable names a program looks up by name (instance_variable_get, _set, _defined? and remove_instance_variable,
// as a plain call or a literal send): a literal's goes to `literals`. True when they may be any: `instance_variables`, a name
// that is not a literal, or one of these methods used as a Symbol value.
bool looks_up_any_ivar(const mrb::Irep &irep, std::set<std::string> &literals) {
  static const std::set<std::string> kIvarCalls = {"instance_variable_get", "instance_variable_set", "instance_variable_defined?",
                                                   "remove_instance_variable"};
  bool named = false;
  const auto note = [&](const std::string &name) { named = named || kIvarCalls.count(name) != 0; };
  for (const std::string &sym : irep.syms) {
    if (sym == "instance_variables") return true;
    note(sym);
  }
  for (const mrb::Pool &p : irep.pool)
    if (p.kind == mrb::Pool::Kind::Str) note(p.s);
  if (named) {
    const std::vector<mrb::Insn> &insns = decode_lowered(irep);
    std::size_t values = 0, sent = 0;  // the names as values, and the literal sends that take one
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      if ((in.op == mrb::OP_LOADSYM && kIvarCalls.count(sym_at(irep, in.args.at(1), in.pc)) != 0) ||
          ((in.op == mrb::OP_STRING || in.op == mrb::OP_FSTRING || in.op == mrb::OP_SYMBOL) &&
           pool_at(irep, in.args.at(1), in.pc).kind == mrb::Pool::Kind::Str &&
           kIvarCalls.count(pool_at(irep, in.args.at(1), in.pc).s) != 0))
        ++values;
      if (!is_send(in.op)) continue;
      const CallShape cs = call_shape(irep, insns, i);
      if (kIvarCalls.count(cs.name) == 0) continue;
      if (kIvarCalls.count(sym_at(irep, in.args.at(1), in.pc)) == 0) ++sent;
      std::string lit;
      if (cs.n == 0) continue;
      if (cs.n == 15 || !literal_name(irep, insns, i, cs.base + 1, lit)) return true;
      literals.insert(lit);
    }
    if (values > sent) return true;
  }
  for (const auto &child : irep.reps)
    if (looks_up_any_ivar(child, literals)) return true;
  return false;
}

// --no-sym-names: a name made at run time meets the program's symbols by its string. A program with a run-time accessor
// (dyn_reader, dyn_writer: the method's name and its instance variable's are run-time values) or a singleton alias of a
// computed name keeps every symbol's string; one with a define_method of a computed name keeps the names it may define
// (dm_names); one that looks up instance variables by a computed name keeps theirs (looks_up_any_ivar). Only strings are
// added, as above.
void keep_runtime_names(Shared &sh, const mrb::Irep &root) {
  const bool all = sh.dyn_reader >= 0 || sh.dyn_writer >= 0 || sh.singleton_alias_dyn;
  std::set<std::string> literals;
  const bool ivars = all || looks_up_any_ivar(root, literals);
  const auto kept = [&](const std::string &name) {
    if (all) return true;
    if (name.size() >= 2 && name[0] == '@' && name[1] != '@') return ivars || literals.count(name) != 0;
    return sh.dm_dynamic && std::any_of(sh.dm_names.begin(), sh.dm_names.end(),
                                        [&](const auto &dm) { return glob_match(dm.second, name); });
  };
  for (const auto &entry : sh.sym_ids) {
    if (!kept(entry.first)) continue;
    symbol_data(sh, entry.first);
    sh.str_sym_names.insert(entry.first);
  }
}

void static_names_table(Shared &sh) {
  for (const std::string &name : sh.defined) symbol_data(sh, name);  // a def's name is a static name too
  for (const auto &named : sh.methods_named) symbol_data(sh, named.first);
  std::vector<std::string> names;
  for (const auto &entry : sh.symbols) {
    // ivar/cvar names (@x, @@x), strings with "::" or whitespace/slashes, and uppercase constants that are not
    // defined/native method names can never be method names in mrbbc_find_dyn.
    if (!entry.first.empty() && entry.first[0] == '@') continue;
    if (entry.first.find("::") != std::string::npos ||
        entry.first.find_first_of(" \t\r\n/\\") != std::string::npos)
      continue;
    if (!entry.first.empty() && entry.first[0] >= 'A' && entry.first[0] <= 'Z' &&
        sh.defined.count(entry.first) == 0 && sh.methods_named.count(entry.first) == 0 &&
        sh.native_names.count(entry.first) == 0)
      continue;
    names.push_back(entry.second);
  }
  // number_sym_ids's searchable symtab holds every one of these names, so the runtime checks a computed send against it
  if (names.empty() || (g_sym_ids && !g_strip_symtab && !sh.sym_id_items.empty() && sh.symbols.size() <= 65535)) return;
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes), n = names.size();
  sh.data << "(global \"mrbbc_static_names\" (const (array " << n << " (ptr char))) " << n * pb << " " << pb << " (static) (init";
  std::size_t k = 0;
  for (const std::string &sym : names) sh.data << " (addr " << k++ * pb << " (ptr char) @\"" << sym << "\" 0)";
  sh.data << "))\n";
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) throw std::runtime_error("static names: the module has no mrb_irep_0");
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  // mrbbc_symtab_init stays the first call of mrb_irep_0 (--sym-ids, sym_arg).
  const std::string symtab_init = "  (eval (call void &\"mrbbc_symtab_init";
  if (text.compare(body, symtab_init.size(), symtab_init) == 0) body = text.find('\n', body) + 1;
  text.insert(body, "  (eval (call void &\"mrbbc_static_names_init\" @\"mrbbc_static_names\" (const long " + std::to_string(n) + ")))\n");
}

// COMPUTED_SEND_GUARD: the names a computed send may not select (flow_guard_names), for the runtime's lookups of a computed
// name (mrbbc_send_guard_init, called in mrb_irep_0 as mrbbc_static_names_init is): two texts of names, each between
// spaces: the strict names, and the ones refused when the receiver has no method of the program's of the name.
std::vector<std::string> flow_guard_names(bool strict);
void send_guard_table(Shared &sh) {
  std::string call = "  (eval (call void &\"mrbbc_send_guard_init\"";
  for (const bool strict : {true, false}) {
    const std::string global = strict ? "mrbbc_send_guard_strict" : "mrbbc_send_guard_own";
    std::string text = " ";
    for (const std::string &name : flow_guard_names(strict)) text += name + " ";
    add_data(sh, global, text);
    call += " @\"" + global + "\"";
  }
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) throw std::runtime_error("send guard: the module has no mrb_irep_0");
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  const std::string symtab_init = "  (eval (call void &\"mrbbc_symtab_init";
  if (text.compare(body, symtab_init.size(), symtab_init) == 0) body = text.find('\n', body) + 1;
  text.insert(body, call + "))\n");
}

// The first thing of a lowered program (the 8-byte layout): a call of the runtime's function for the lowering's value of
// FLONUM, so that a runtime built with the other does not link (mrbrt.c).
void flonum_abi_call(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  const std::string symtab_init = "  (eval (call void &\"mrbbc_symtab_init";
  if (text.compare(body, symtab_init.size(), symtab_init) == 0) body = text.find('\n', body) + 1;
  text.insert(body, std::string("  (eval (call void &\"") + (g_flonum ? "mrbbc_abi_flonum" : "mrbbc_abi_boxed_flt") + "\"))\n");
}

// A closed-world program says its constants are final, first thing (mrbbc_consts_final in mrbrt.c; --no-const-final leaves it
// out). One that calls Object.__end_boot says when it has booted, and the rule starts there.
void consts_final_call(Shared &sh) {
  std::string &text = sh.functions;
  std::size_t body = text.find("(function \"mrb_irep_0\" ");
  if (body == std::string::npos) return;
  body = text.find('\n', body) + 1;
  while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
  // mrbbc_symtab_init stays the first call of mrb_irep_0 (--sym-ids, sym_arg).
  const std::string symtab_init = "  (eval (call void &\"mrbbc_symtab_init";
  if (text.compare(body, symtab_init.size(), symtab_init) == 0) body = text.find('\n', body) + 1;
  text.insert(body, "  (eval (call void &\"mrbbc_consts_final\"))\n");
}

// The name table as one string blob, a name that ends another stored as its tail, and a little-endian 16-bit offset per
// index (mrbrt.c's sym_at). Offsets past 64 KiB: an index at or past `split` whose 16 bits are below `high` adds 0x10000.
// That holds because the blob starts with `high` bytes of groups whose indexes are all below `split` and ends with `high`
// bytes of groups whose indexes are all at or past it. False when the names do not fit that form.
struct SymBlob {
  std::string bytes, offs;
  std::size_t split = 0, high = 0;
};
static bool pack_names(const std::vector<std::string> &names, SymBlob &out) {
  struct Group {
    std::size_t host, lo, hi;
  };
  const std::size_t n = names.size();
  std::vector<std::string> str(n), rev(n);
  std::vector<std::size_t> order(n), group_of(n);
  for (std::size_t i = 0; i < n; ++i) {
    str[i] = names[i].substr(0, names[i].find('\0'));  // the table's readers see C strings
    rev[i].assign(str[i].rbegin(), str[i].rend());
    order[i] = i;
  }
  // in reverse order of the reversed names, a name that ends another follows it or one that the other also ends with
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return rev[a] < rev[b]; });
  std::vector<Group> groups;
  for (std::size_t k = n; k-- > 0;) {
    const std::size_t i = order[k];
    if (groups.empty() || rev[groups.back().host].compare(0, rev[i].size(), rev[i]) != 0) groups.push_back({i, i, i});
    Group &g = groups.back();
    g.lo = std::min(g.lo, i);
    g.hi = std::max(g.hi, i);
    group_of[i] = groups.size() - 1;
  }
  std::size_t size = 0;
  for (const Group &g : groups) size += str[g.host].size() + 1;
  if (size > 0x20000) return false;
  out.high = size > 0x10000 ? size - 0x10000 : 0;
  std::vector<int> part;
  bool fits = false;
  for (std::size_t split : {out.high == 0 ? n : n / 2, n / 4, n - n / 4}) {
    std::size_t bytes[3] = {0, 0, 0};
    part.assign(groups.size(), 1);
    for (std::size_t j = 0; j < groups.size(); ++j) {
      part[j] = groups[j].hi < split ? 0 : groups[j].lo >= split ? 2 : 1;
      bytes[part[j]] += str[groups[j].host].size() + 1;
    }
    out.split = split;
    fits = bytes[0] >= out.high && bytes[2] >= out.high;
    if (fits) break;
  }
  if (!fits) return false;
  std::vector<std::size_t> layout(groups.size()), at(groups.size());
  for (std::size_t j = 0; j < groups.size(); ++j) layout[j] = j;
  std::sort(layout.begin(), layout.end(), [&](std::size_t a, std::size_t b) {
    return std::make_pair(part[a], groups[a].host) < std::make_pair(part[b], groups[b].host);
  });
  for (std::size_t j : layout) {
    at[j] = out.bytes.size();
    out.bytes += str[groups[j].host];
    out.bytes += '\0';
  }
  for (std::size_t i = 0; i < n; ++i) {
    const std::size_t off = at[group_of[i]] + str[groups[group_of[i]].host].size() - str[i].size();
    out.offs += static_cast<char>(off & 0xff);
    out.offs += static_cast<char>((off >> 8) & 0xff);
  }
  return true;
}

// The name strings' items (symbol_data) that text refers to
void sym_items_used(const std::string &text, std::set<std::string> &used) {
  static const std::string ref = "@\"mrbbc_sym";
  for (std::size_t at = text.find(ref); at != std::string::npos; at = text.find(ref, at)) {
    const std::size_t end = text.find('"', at + ref.size());
    used.insert(text.substr(at + 2, end - at - 2));
    at = end;
  }
}

// A name's string that --no-sym-names' table left out would become another symbol than the name's index when the runtime
// reads it, so the module must have no reference to one.
void check_dropped_names(const Shared &sh) {
  if (sh.dropped_names.empty()) return;
  std::set<std::string> used;
  sym_items_used(sh.functions, used);
  sym_items_used(sh.data.str(), used);
  for (const auto &[name, item] : sh.symbols)
    if (sh.dropped_names.count(item) != 0 && used.count(item) != 0)
      throw std::runtime_error("--no-sym-names: the string of '" + name + "' is used but not in mrbbc_symtab");
}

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
  std::size_t n_named = n;
  if (g_strip_symtab && g_no_sym_names) {
    // Runtime C helpers (mrbbc_binop, Hash, puts, to_enum, etc.) look up these protocol/operator names by C string.
    static const char *const kProtocolNames[] = {
        "+", "-", "*", "/", "<", "<=", ">", ">=", "==", "===", "!=", "**", "%", "&", "|", "^", "<=>", ">>", "<<",
        "[]", "[]=", "each", "succ", "to_s", "to_i", "to_f", "to_a", "to_h", "to_sym", "hash", "eql?",
        "initialize", "initialize_copy", "method_missing", "respond_to_missing?", "const_missing",
        "included", "extended", "prepended", "prepend_features", "method_added", "singleton_method_added", "inherited", "const_added",
        "puts", "print", "write", "result"};
    for (const char *op : kProtocolNames) {
      if (sh.sym_ids.count(op) != 0) {
        symbol_data(sh, op);
        sh.str_sym_names.insert(op);
      }
    }
    // a method of the program with a name the runtime itself looks up (to_ary, coerce, first)
    for (const char *name : mrbbc_runtime_names) {
      if (sh.sym_ids.count(name) == 0 || (sh.defined.count(name) == 0 && sh.methods_named.count(name) == 0)) continue;
      symbol_data(sh, name);
      sh.str_sym_names.insert(name);
    }
    // a native method, whose row in the host's method table is matched by its name, and a method the host calls by its name
    for (const auto *names : {&sh.native_names, &sh.keep_names}) {
      for (const std::string &name : *names) {
        if (sh.sym_ids.count(name) == 0) continue;
        symbol_data(sh, name);
        sh.str_sym_names.insert(name);
      }
    }
    auto it = std::stable_partition(order.begin(), order.end(), [&](std::size_t idx) {
      return sh.str_sym_names.count(sh.sym_id_items[idx]) != 0;
    });
    n_named = static_cast<std::size_t>(it - order.begin());
  }
  // The table (below) as two name-ordered runs, so it needs no sorted index: the kSymtabHead most used names, whose
  // indexes are the short immediates, then every other name of the module. Falls back to use order and an index when
  // the runs cannot be searched (two names alike) or do not fit 16 bits.
  std::map<std::string, std::string> name_of;
  for (const auto &[name, item] : sh.symbols) name_of[item] = name;
  std::vector<std::string> items;  // the table
  bool runs = false;
  if (!g_strip_symtab) {
    for (std::size_t k = 0; k < n; ++k) items.push_back(sh.sym_id_items[order[k]]);
    const std::set<std::string> indexed(items.begin(), items.end());
    std::set<std::string> names;
    for (const auto &[name, item] : sh.symbols) {
      if (indexed.count(item) == 0 && name.find('\0') == std::string::npos) items.push_back(item);
    }
    for (const std::string &item : items) names.insert(name_of[item].c_str());  // as the runtime compares them
    runs = names.size() == items.size() && items.size() <= 65535;
    if (runs) {
      const auto by_name = [&](const std::string &a, const std::string &b) { return name_of[a] < name_of[b]; };
      const auto tail = items.begin() + static_cast<std::ptrdiff_t>(std::min(items.size(), kSymtabHead));
      std::sort(items.begin(), tail, by_name);
      std::sort(tail, items.end(), by_name);
    }
  }
  std::vector<std::size_t> index(n);
  for (std::size_t k = 0; k < n; ++k) index[order[k]] = k;
  // --no-sym-names: the table is every name that keeps its string (str_sym_names) or whose string the module refers to, as
  // two such runs, so that a name the program hands over as a string (an ivar's, a constant's) takes no RAM. The indexes past
  // it have no name. check_dropped_names: nothing written after this refers to a string left out.
  std::vector<std::string> named;
  std::size_t total_ids = n;
  if (g_strip_symtab && g_no_sym_names) {
    std::set<std::string> used(sh.lit_names.begin(), sh.lit_names.end());
    used.insert(sh.def_names.begin(), sh.def_names.end());
    sym_items_used(text, used);
    sym_items_used(sh.data.str(), used);
    const auto keeps = [&](const std::string &name) {
      const auto it = sh.symbols.find(name);
      return it != sh.symbols.end() && name.find('\0') == std::string::npos &&
             (sh.str_sym_names.count(name) != 0 || used.count(it->second) != 0);
    };
    std::vector<std::size_t> unnamed;
    for (const std::size_t id : order) {
      const std::string &name = sh.sym_id_items[id];
      if (keeps(name)) named.push_back(name);
      else unnamed.push_back(id);
    }
    const std::set<std::string> indexed(named.begin(), named.end());
    for (const auto &[name, item] : sh.symbols)
      if (indexed.count(name) == 0 && keeps(name)) named.push_back(name);
    total_ids = named.size() + unnamed.size();
    if (total_ids <= 65535) {
      const auto tail = named.begin() + static_cast<std::ptrdiff_t>(std::min(named.size(), kSymtabHead));
      std::sort(named.begin(), tail);
      std::sort(tail, named.end());
      std::map<std::string, std::size_t> at;
      for (std::size_t k = 0; k < named.size(); ++k) at.emplace(named[k], k);
      for (std::size_t k = 0; k < n; ++k)
        if (const auto it = at.find(sh.sym_id_items[k]); it != at.end()) index[k] = it->second;
      for (std::size_t k = 0; k < unnamed.size(); ++k) index[unnamed[k]] = named.size() + k;
      for (const auto &[name, item] : sh.symbols)
        if (at.count(name) == 0 && name.find('\0') == std::string::npos) sh.dropped_names.insert(item);
    } else {
      named.clear();
    }
  }
  if (runs) {  // a name's index is where its item went
    std::map<std::string, std::size_t> at;
    for (std::size_t k = 0; k < items.size(); ++k) at.emplace(items[k], k);
    for (std::size_t k = 0; k < n; ++k) index[k] = at.at(sh.sym_id_items[k]);
  }
  sh.sym_final = index;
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
  if (g_strip_symtab) {
    if (!named.empty()) {
      std::vector<std::string> named_items;
      named_items.reserve(named.size());
      for (const std::string &name : named) named_items.push_back(sh.symbols.at(name));
      emit_name_items(sh, "mrbbc_symtab", named_items);
      out.insert(body, "  (eval (call void &\"mrbbc_symtab_extra\" (const long " + std::to_string(total_ids) + ")))\n");
      out.insert(body, "  (eval (call void &\"mrbbc_symtab_init\" @\"mrbbc_symtab\" (const long " +
                           std::to_string(named.size()) + ") @\"mrbbc_symtab\"))\n");
    } else if (g_no_sym_names && n_named > 0) {
      std::vector<std::string> named_items;
      named_items.reserve(n_named);
      for (std::size_t k = 0; k < n_named; ++k) named_items.push_back(sh.symbols.at(sh.sym_id_items[order[k]]));
      emit_name_items(sh, "mrbbc_symtab", named_items);
      if (n > n_named) {
        out.insert(body, "  (eval (call void &\"mrbbc_symtab_extra\" (const long " + std::to_string(n) + ")))\n");
      }
      out.insert(body, "  (eval (call void &\"mrbbc_symtab_init\" @\"mrbbc_symtab\" (const long " +
                           std::to_string(n_named) + ") (const long 0)))\n");
    } else {
      out.insert(body, "  (eval (call void &\"mrbbc_symtab_init\" (const long 0) (const long " +
                           std::to_string(n) + ") (const long 0)))\n");
    }
    text = std::move(out);
    for (std::size_t k = 0; k < n; ++k) sh.symtab_at.emplace(sh.sym_id_items[k], index[k]);
    for (std::size_t k = 0; k < named.size(); ++k) sh.symtab_at.emplace(named[k], k);
    return;
  }
  // The table is every symbol name of the module (the ones sym_arg indexes first), so the runtime keeps them in ROM
  // (mrbrt.c's ROM symbols); past 65535 names the sorted index is 32-bit.
  const std::size_t total = items.size();
  if (runs && total > 0) {
    std::vector<std::string> names;
    names.reserve(total);
    for (const std::string &item : items) names.push_back(name_of[item]);
    SymBlob blob;
    if (pack_names(names, blob)) {
      add_data(sh, "mrbbc_symblob", blob.bytes);
      add_data(sh, "mrbbc_symoffs", blob.offs);
      out.insert(body, "  (eval (call void &\"mrbbc_symtab_init_blob\" @\"mrbbc_symblob\" @\"mrbbc_symoffs\" (const long " +
                           std::to_string(total) + ") (const long " + std::to_string(blob.split) + ") (const long " +
                           std::to_string(blob.high) + ")))\n");
      text = std::move(out);
      for (std::size_t k = 0; k < total; ++k) sh.symtab_at.emplace(items[k], k);
      return;
    }
  }
  std::string searched = "\"mrbbc_symtab\"";
  std::size_t count = total;
  if (!runs) {
    std::vector<std::size_t> by_name(total);
    for (std::size_t k = 0; k < total; ++k) by_name[k] = k;
    std::sort(by_name.begin(), by_name.end(), [&](std::size_t a, std::size_t b) { return name_of[items[a]] < name_of[items[b]]; });
    bool unique = total > 0;  // (two items of one name cannot be told apart by the search)
    for (std::size_t k = 1; k < total; ++k) unique = unique && name_of[items[by_name[k - 1]]] != name_of[items[by_name[k]]];
    std::string sorted_bytes;
    if (unique) {
      for (std::size_t k : by_name) {
        sorted_bytes += static_cast<char>(k & 0xff);
        sorted_bytes += static_cast<char>(k >> 8);
        if (total > 65535) {  // 32-bit indexes (mrbrt.c's symtab_wide)
          sorted_bytes += static_cast<char>(k >> 16);
          sorted_bytes += static_cast<char>(k >> 24);
        }
      }
      add_data(sh, "mrbbc_symtab_sorted", sorted_bytes);
      searched = "\"mrbbc_symtab_sorted\"";
    } else {
      count = 0;
    }
  }
  out.insert(body, "  (eval (call void &\"mrbbc_symtab_init\" @\"mrbbc_symtab\" (const long " + std::to_string(count) +
                       ") @" + searched + "))\n");
  text = std::move(out);
  const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
  sh.data << "(global \"mrbbc_symtab\" (const (array " << total << " (ptr char))) " << total * pb << " " << pb << " (static) (init";
  for (std::size_t k = 0; k < total; ++k) sh.data << " (addr " << k * pb << " (ptr char) @\"" << items[k] << "\" 0)";
  sh.data << "))\n";
  for (std::size_t k = 0; k < total; ++k) sh.symtab_at.emplace(items[k], k);
}

// COMPACT: mrbbc_symcells, the words of the program's Symbol literals (sym_word), and the call that makes them, right after the
// table of names is there.
void sym_cells_fill(Shared &sh) {
  const std::size_t n = sh.sym_cell_names.size();
  if (n == 0) return;
  std::string at;
  for (const std::string &name : sh.sym_cell_names) {
    const std::size_t k = sh.sym_final.at(static_cast<std::size_t>(sh.sym_ids.at(name)));
    for (int b = 0; b < 4; ++b) at += static_cast<char>((k >> (8 * b)) & 0xff);
  }
  add_data(sh, "mrbbc_symcell_ids", at);
  const std::string bytes = std::to_string(n * static_cast<std::size_t>(g_value_bytes));
  sh.data << "(global \"mrbbc_symcells\" (array " << bytes << " char) " << bytes << " " << g_value_bytes << " (static) (init (zero 0 "
          << bytes << ")))\n";
  const std::size_t init = sh.functions.find("  (eval (call void &\"mrbbc_symtab_init");
  if (init == std::string::npos) throw std::runtime_error("sym_cells_fill: the module has no mrbbc_symtab_init call");
  sh.functions.insert(sh.functions.find('\n', init) + 1,
                      "  (eval (call void &\"mrbbc_sym_cells\" @\"mrbbc_symcells\" @\"mrbbc_symcell_ids\" (const long " + std::to_string(n) + ")))\n");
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
        text.find("(param %5 \"argc_kw\" long)", at) > body) {
      out.append(text, from, at + head.size() - from);
      from = at + head.size();
      continue;
    }
    ++body;
    while (text.compare(body, 8, "  (slot ") == 0) body = text.find('\n', body) + 1;
    out.append(text, from, body - from);
    // the count and the flag from the packed word (kMethodParams), in registers of the hook's own: not every body unpacks it
    out += "  (let %90010 long (cshr long %5 (const int 2)))\n  (let %90011 long (and long %5 (const long 3)))\n"
           "  (eval (call void &\"mrbbc_world_enter_call\" (const int " + text.substr(digits, end - digits) +
           ") %1 %2 %90010 %90011))\n";
    from = body;
  }
  out.append(text, from, std::string::npos);
  return out;
}

// The instruction of body at pc.
mrb::Insn pblk_insn_at(const mrb::Irep &body, std::size_t pc) {
  for (const mrb::Insn &in : decode_lowered(body)) {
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
  for (std::size_t i = 0, e = 0; i < sh.spec.pending.size() || e < sh.rows.entries.size();) {
    if (i >= sh.spec.pending.size()) {
      // (a row's entry: the body again, its sends of a predicted parameter guarded; no type facts)
      const RowEntry entry = sh.rows.entries[e];
      sh.rows.seed = entry.syms;
      sh.rows.seed_irep = method_body(sh, entry.m);
      lower_irep(sh, *method_body(sh, entry.m), "mrb_m" + std::to_string(entry.m) + "_t" + std::to_string(kRowEntryBase + e), Kind::Method);
      sh.rows.seed_irep = nullptr;
      ++e;
      continue;
    }
    const auto [m, k] = sh.spec.pending[i];
    const std::vector<int> t = sh.spec.variants[m][static_cast<std::size_t>(k)];
    sh.spec.seed.clear();
    for (std::size_t j = 0; j < t.size(); ++j) {
      if (t[j] != kTyNone) sh.spec.seed[static_cast<std::uint32_t>(j + 1)] = t[j];
    }
    sh.spec.seed_irep = method_body(sh, m);
    lower_irep(sh, *method_body(sh, m), "mrb_m" + std::to_string(m) + "_t" + std::to_string(k), Kind::Method);
    sh.spec.seed_irep = nullptr;
    ++i;
  }
}

// The method numbers by name (methods_named): the program's defs, accessors, and the aliases' lists.
void name_methods(Shared &sh) {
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
  // An alias of a method the program does not define (blank? for empty?: a builtin) is a method of the runtime's (ALIAS_BUILTIN,
  // mrbbc_alias), so a call of its name is looked up at run time and a number outside the program's is a native call.
  // An alias of such an alias is one too (`alias older old`), in whatever order the scan met them.
  do {
    changed = false;
    for (const auto &alias : sh.aliases) {
      // (`alias_method :require, :require` of a builtin defines nothing: mrbbc_alias)
      if (alias.first != alias.second && sh.native_names.count(alias.first) == 0 &&
          (mruby_builtin_name(alias.second) || sh.native_names.count(alias.second) != 0 ||
           (sh.defined.count(alias.second) == 0 && sh.methods_named[alias.second].empty()))) {
        sh.native_names.insert(alias.first);
        changed = true;
      }
    }
  } while (changed);
}

// The calls of a method's function (mrb_m<N> and its _y and _t<K> entries) pass the count and the keyword flag as one word
// (kMethodParams): two constants fold into one, and other operands are packed by two lets before the call's line, in
// registers past any the lowering numbers (%95000 up).
static std::string pack_method_calls(const std::string &text) {
  static const std::string head = "(call void &\"mrb_m";
  auto method_name = [](const std::string &n) {
    std::size_t i = 0;
    while (i < n.size() && std::isdigit(static_cast<unsigned char>(n[i]))) ++i;
    if (i == 0) return false;
    if (i == n.size()) return true;
    if (n.compare(i, std::string::npos, "_y") == 0) return true;
    if (n.compare(i, 2, "_t") != 0 || i + 2 == n.size()) return false;
    for (std::size_t j = i + 2; j < n.size(); ++j)
      if (!std::isdigit(static_cast<unsigned char>(n[j]))) return false;
    return true;
  };
  auto const_long = [](const std::string &op, long long &v) {
    static const std::string k = "(const long ";
    if (op.compare(0, k.size(), k) != 0 || op.back() != ')') return false;
    const std::string d = op.substr(k.size(), op.size() - k.size() - 1);
    if (d.empty() || d.find_first_not_of("-0123456789") != std::string::npos) return false;
    v = std::stoll(d);
    return true;
  };
  long reg = 95000;
  std::string out;
  out.reserve(text.size() + text.size() / 16);
  // Only the lines with such a call are read: the text between two of them is written as one piece.
  const std::string_view tv(text);
  const std::boyer_moore_horspool_searcher<const char *> find_head(head.data(), head.data() + head.size());
  std::size_t done = 0;  // the text before it is written
  for (std::size_t at = 0; at < tv.size();) {
    const char *const hit = std::search(tv.data() + at, tv.data() + tv.size(), find_head);
    if (hit == tv.data() + tv.size()) break;
    const std::size_t h = static_cast<std::size_t>(hit - tv.data());
    const std::size_t bol = tv.rfind('\n', h) + 1, eol = line_end(tv, h);  // (npos + 1 is 0)
    out.append(tv.substr(done, bol - done));
    done = at = eol < tv.size() ? eol + 1 : eol;
    std::string line(tv.substr(bol, eol - bol));
    std::string pre;
    for (std::size_t at = line.find(head); at != std::string::npos; at = line.find(head, at + 1)) {
      const std::size_t name_at = at + head.size() - 5, name_end = line.find('"', name_at);
      if (name_end == std::string::npos || !method_name(line.substr(name_at + 5, name_end - name_at - 5))) continue;
      std::vector<std::pair<std::size_t, std::size_t>> ops;  // each operand's start and length
      std::size_t i = name_end + 1;
      for (;;) {
        while (i < line.size() && line[i] == ' ') ++i;
        if (i >= line.size() || line[i] == ')') break;
        const std::size_t b = i;
        int depth = 0;
        for (; i < line.size(); ++i) {
          if (line[i] == '(') ++depth;
          else if (line[i] == ')') {
            if (depth == 0) break;
            if (--depth == 0) { ++i; break; }
          } else if (line[i] == ' ' && depth == 0) break;
        }
        ops.emplace_back(b, i - b);
      }
      if (ops.size() != 5) continue;
      const std::string argc = line.substr(ops[3].first, ops[3].second), kw = line.substr(ops[4].first, ops[4].second);
      long long a = 0, k = 0;
      std::string packed;
      if (const_long(argc, a) && const_long(kw, k)) {
        packed = "(const long " + std::to_string(a * 4 + k) + ")";
      } else {
        for (const std::string &op : {argc, kw}) {
          if (op[0] == '%' && line.find("(let " + op + " ") != std::string::npos)
            throw std::runtime_error("malformed: a method call's count is defined on its own line: " + line);
        }
        const std::string r1 = "%" + std::to_string(reg_after(reg, 96000, 3000000)), r2 = "%" + std::to_string(reg_after(reg, 96000, 3000000));
        pre += "  (let " + r1 + " long (wshl long " + argc + " (const int 2)))\n  (let " + r2 + " long (or long " + r1 + " " + kw + "))\n";
        packed = r2;
      }
      line.replace(ops[3].first, ops[4].first + ops[4].second - ops[3].first, packed);
    }
    out += pre;
    out += line;
    out += '\n';
  }
  append_rest(out, tv, done);
  return out;
}

// Whether an IR line is `  (let NAME TYPE VALUE`, VALUE its end.
static bool lets_value(std::string_view l, const std::string &value) {
  return l.compare(0, 7, "  (let ") == 0 && l.size() > value.size() && l.compare(l.size() - value.size(), value.size(), value) == 0;
}

// A direct call of a method's function that an unwind check follows (`(eval (call void &"mrb_mN" ...))`, alone or as the one
// call of an `(if %h (then ...))`, then `(let %p bool (call bool &"mrbbc_unwinding"))`) tests the flag the function returns
// (kMethodFlag) instead; a branch not taken leaves 0, as nothing ran that could leave an exit pending. Registers %96000 up.
static std::string fold_direct_unwind(const std::string &text) {
  static const std::string call = "(eval (call void &\"mrb_m", check = "(call bool &\"mrbbc_unwinding\"))";
  long reg = 96000;
  std::string out;
  out.reserve(text.size() + text.size() / 16);
  // Only the lines with such a call are read (and the line a fold wrote, which stands for the text's line after the call's):
  // the text between two of them is written as one piece.
  const std::string_view tv(text);
  const std::boyer_moore_horspool_searcher<const char *> find_call(call.data(), call.data() + call.size());
  std::size_t done = 0;  // the text before it is written
  std::string folded;    // the line a fold wrote in place of the text's line at `at`
  bool has_folded = false;
  for (std::size_t at = 0; at < tv.size();) {
    std::size_t bol = at;
    if (!has_folded) {
      const char *const hit = std::search(tv.data() + at, tv.data() + tv.size(), find_call);
      if (hit == tv.data() + tv.size()) break;
      bol = tv.rfind('\n', static_cast<std::size_t>(hit - tv.data())) + 1;  // (npos + 1 is 0)
    }
    const std::size_t eol = line_end(tv, bol), next = eol < tv.size() ? eol + 1 : eol;
    const bool own = has_folded;  // l is not the text's line, which is passed over
    const std::string l = own ? std::move(folded) : std::string(tv.substr(bol, eol - bol));
    has_folded = false;
    at = next;
    if (own) done = next;
    const std::size_t at_call = l.find(call);
    const std::string_view after = next < tv.size() ? tv.substr(next, line_end(tv, next) - next) : std::string_view();
    const bool next_checks = next < tv.size() && lets_value(after, check);
    if (at_call == std::string::npos || !next_checks || l.find(call, at_call + 1) != std::string::npos) {
      if (own) {
        out += l;
        out += '\n';
      }
      continue;
    }
    // the name: mrb_m<digits>, _y or _t<digits> (not a region's _r)
    const std::size_t name_at = at_call + call.size(), name_end = l.find('"', name_at);
    std::size_t d = name_at;
    while (d < name_end && std::isdigit(static_cast<unsigned char>(l[d]))) ++d;
    const std::string sfx = l.substr(d, name_end - d);
    const bool tail_ok = sfx.empty() || sfx == "_y" || (sfx.size() > 2 && sfx.compare(0, 2, "_t") == 0 &&
                                                         sfx.find_first_not_of("0123456789", 2) == std::string::npos);
    // the eval's end: its parentheses balanced from at
    int depth = 0;
    std::size_t end = at_call;
    for (; end < l.size(); ++end) {
      if (l[end] == '(') ++depth;
      else if (l[end] == ')' && --depth == 0) break;
    }
    const bool alone = at_call == 2 && end + 1 == l.size();
    const bool in_then = l.compare(0, 6, "  (if ") == 0 && l.find(" (then ") != std::string::npos &&
                         l.compare(end + 1, std::string::npos, "))") == 0 && l.find("(else") == std::string::npos;
    if (d == name_at || !tail_ok || end >= l.size() || (!alone && !in_then)) {
      if (own) {
        out += l;
        out += '\n';
      }
      continue;
    }
    if (!own) {  // (the text up to this line, which the fold writes anew)
      out.append(tv.substr(done, bol - done));
      done = next;
    }
    const std::string inner = l.substr(at_call + 6, end - at_call - 6);  // (call void &"mrb_m..." ...)
    const std::string called = "(call int " + inner.substr(11);
    const std::string checked(after);
    const std::size_t p_end = checked.find(" bool ");
    const std::string p = checked.substr(7, p_end - 7);
    const std::string t = "%" + std::to_string(reg_after(reg, 100000, 4000000));
    if (alone) {
      out += "  (let " + t + " int " + called + ")\n";
      folded = "  (let " + p + " bool (ne int " + t + " (const int 0)))";
    } else {
      const std::string r = "%" + std::to_string(reg_after(reg, 100000, 4000000));
      out += "  (let " + r + " int (const int 0))\n";
      out += l.substr(0, at_call) + "(let " + t + " int " + called + ") (set " + r + " " + t + ")" + l.substr(end + 1) + "\n";
      folded = "  (let " + p + " bool (ne int " + r + " (const int 0)))";
    }
    has_folded = true;
  }
  append_rest(out, tv, done);
  return out;
}

// The bodies of the module, for COMPACT's default.
std::size_t irep_count(const mrb::Irep &irep) {
  std::size_t n = 1;
  for (const mrb::Irep &r : irep.reps) n += irep_count(r);
  return n;
}
constexpr std::size_t kCompactIreps = 20000;

// Whether the body or one inside it names the symbol.
bool irep_names(const mrb::Irep &irep, const std::string &name) {
  return std::find(irep.syms.begin(), irep.syms.end(), name) != irep.syms.end() ||
         std::any_of(irep.reps.begin(), irep.reps.end(), [&](const mrb::Irep &r) { return irep_names(r, name); });
}

std::string lower_module(const mrb::Module &module, const std::string &source_name, const LowerOptions &given) {
  LowerOptions options = given;
  g_utf8_strings = irep_names(module.root(), "__utf8_strings");
  g_big_endian = options.big_endian;
  g_compact = !options.module_mode && (options.compact < 0 ? irep_count(module.root()) >= kCompactIreps : options.compact != 0);
  if (g_compact) {
    options.no_enter_inline = options.no_send_ic_inline = options.no_inline_calls = true;
    options.no_flt_inline = options.no_mul_inline = options.no_ivar_direct = true;
  }
  if (options.value_bytes != 16 && options.value_bytes != 8 && options.value_bytes != 4) {
    throw std::runtime_error("the value layout is 16, 8 or 4 bytes");
  }
  if (options.pointer_bytes != 8 && options.pointer_bytes != 4) throw std::runtime_error("the pointer size is 8 or 4 bytes");
  g_value_bytes = options.value_bytes;
  g_pointer_bytes = options.pointer_bytes;
  g_no_ic = options.no_ic;
  g_call_error_bytes = options.call_error_bytes;
  g_max_depth = options.max_depth;
  g_gc_split = options.gc_split;
  g_rc_counts = options.rc_counts;
  g_rc_heap = options.rc_counts || options.rc_heap_counts;
  g_live_roots = options.live_roots;
  g_frame_dead = options.frame_dead;
  g_slow_rare = options.slow_rare;
  g_accessor_cell = options.accessor_cell;
  g_ver_loops = options.ver_loops;
  g_vec_loops = options.vec_loops;
  g_ver_regions = options.ver_regions;
  g_ver_kernel = options.ver_kernel;
  g_ver_hoist = options.ver_hoist;
  g_shared_dispatch = options.shared_dispatch;
  g_direct_static_sends = options.direct_static_sends;
  g_call_facts = options.call_facts;
  g_type_flow = options.type_flow;
  g_array_elems = options.array_elems;
  g_struct_flow = options.struct_flow;
  g_row_dispatch = options.row_dispatch;
  g_fast_entry = options.fast_entry;
  g_fe_calls = !options.world_enter;
  g_fe_fns.clear();
  g_fe_open.clear();
  g_fe_writes.clear();
  g_fe_args.clear();
  g_fe_text.clear();
  g_static_dyn_sends = options.static_dynamic_sends;
  g_send_guard = options.send_guard;
  g_literal_respond_to = options.literal_respond_to;
  g_enumerable_mixin = options.enumerable_mixin;
  g_private_names = options.private_names;
  g_typed_natives = &options.typed_natives;
  g_untyped_natives = &options.untyped_natives;
  g_module_natives = &options.module_natives;
  g_direct_sites.clear();
  g_verified_sites.clear();
  g_no_flt_inline = options.no_flt_inline;
  g_flonum = options.value_bytes == 8 && !options.no_flonum;
  g_isa_inline = !options.no_isa_inline;
  g_iter_range_step = !options.no_iter_range_step;
  g_iter_range_temp = !options.no_iter_range_temp;
  g_core_consts = !options.no_core_consts;
  g_const_narrow = !options.no_const_narrow;
  g_core_first = !options.no_core_first;
  g_case_guard = !options.no_case_guard;
  g_no_core_natives = options.no_core_natives;
  g_core_first_natives.clear();
  g_top_direct = !options.no_top_direct;
  g_enter_inline = !options.no_enter_inline;
  g_send_ic_inline = !options.no_send_ic_inline;
  g_attr_site = !options.no_attr_site;
  g_attr_clear = !options.no_attr_clear;
  g_fe_self_site = !options.no_fe_self_site;
  g_fe_last_write = !options.no_fe_last_write;
  g_attr_self_site = !options.no_attr_self_site;
  g_num_short = !options.no_num_short;
  g_flt_round = !options.no_flt_round;
  g_flow_core_results = !options.no_flow_core_results;
  g_check_core_results = options.check_core_results;
  g_unpack_kinds = !options.no_unpack_kinds;
  g_unpack1_kinds = !options.no_unpack1_kinds;
  g_int_iter_drop = !options.no_int_iter_drop;
  g_array_new = !options.no_array_new;
  g_init_free_blocks = !options.no_init_free_blocks;
  g_flow_map_sites = !options.no_flow_map_sites;
  g_flow_iter_params = !options.no_flow_iter_params;
  g_flow_int_ops = !options.no_flow_int_ops;
  g_flow_nil_arith = !options.no_flow_nil_arith;
  g_inline_calls = !options.no_inline_calls;
  g_jump_thread = options.jump_thread;
  g_kw_rebuild_elide = options.kw_rebuild_elide;
  g_cmp_direct = options.cmp_direct && !g_compact;
  g_rt_direct = !options.no_rt_direct;
  g_frame_reuse = !options.no_frame_reuse;
  g_blk_rec_dyn = !options.no_blk_rec_dyn;
  g_blk_rec_wide = !options.no_blk_rec_wide;
  g_kw_rec = !options.no_kw_rec;
  g_thread_state = options.thread_state;
  g_no_mul_inline = options.no_mul_inline;
  g_sym_ids = options.sym_ids && !options.module_mode;
  g_strip_symtab = options.strip_symtab && !options.module_mode;
  g_no_sym_names = options.no_sym_names && !options.module_mode;
  g_ivar_slot_hints = options.ivar_slot_hints;
  g_ivar_direct = !options.no_ivar_direct;
  g_accessor_slot_hints = !options.no_accessor_slot_hints;
  g_def_rows3 = options.def_rows3;
  g_def_rom = !options.no_def_rom;
  g_const_rom = !options.no_const_rom;
  set_module_options(options);
  DecodeCacheGuard decode_cache_guard;
  redef_scan(module, g_module_mode);  // CORE_REDEF_LOWER
  const mrb::Irep &root = module.root();
  Shared sh;
  sh.root = &root;
  load_world(sh, options);
  sh.dbg_filenames = &module.dbg_filenames;
  sh.native_names.insert(options.native_methods.begin(), options.native_methods.end());
  sh.native_owners.insert(options.native_owners.begin(), options.native_owners.end());
  sh.keep_names.insert(options.keep_names.begin(), options.keep_names.end());
  for (const TypedNative &t : options.typed_natives) sh.native_names.insert(t.method);  // a typed native is a native method
  for (const UntypedNative &u : options.untyped_natives) sh.native_names.insert(u.method);  // and an untyped one
  for (const ModuleNative &m : options.module_natives) sh.native_names.insert(m.method);
  if (g_module_mode) sh.native_names.insert("initialize");  // an earlier or later module's initialize is looked up too
  if (options.prune_uncalled) sh.pruned = prune_uncalled_bodies(module, options);
  setup_gems(sh, module, options);
  sh.scope_bodies = !g_module_mode && names_anywhere(root, "remove_const");
  collect(sh, root, Kind::Main, true, true, nullptr);
  populate_block_ireps(sh);
  after_collect(sh);
  if (!g_module_mode && options.refuse_core_redef) core_redef_refuse(sh);  // CORE_REDEF
  redef_unsupported_refuse();
  core_super_aliases(sh);
  collect_define_methods(sh);
  prune_singleton_pairs(sh);
  hint_const_attr_names(sh);
  sh.static_mixins = options.static_mixins;
  const_scope_prepare(sh, module.root());
  block_self_prepare(sh, module.root());
  if (options.direct_static_sends) direct_static_prepare(sh, module.root());
  else shape_proof_prepare(module.root());
  type_class_prepare(sh, module.root());
  g_recv_guards = options.recv_guards;
  g_binding = SendBinding{};
  singleton_walk(module.root(), "", false);
  ivar_layout_prepare(sh, module.root());
  name_methods(sh);
  if (g_source_positions) {
    for (const char *l : {"<main>", "<class>", "block"}) sh.bt_index.emplace(l, 0);
    for (const auto &m : sh.method_names) sh.bt_index.emplace(m.second, 0);
    int n = 0;
    for (auto &e : sh.bt_index) e.second = ++n, sh.bt_labels.push_back(e.first);
  }
  recv_guards_prepare(sh, options.recv_guards_in);
  g_int_inline_all = options.int_inline_in.empty();
  g_int_inline = named_bodies(sh, options.int_inline_in);
  if (options.call_facts) call_facts_prepare(sh, module.root());
  class_pools_prepare(sh, module.root());
  type_flow_prepare(sh, module.root(), options);
  if (options.trace_reflection) trace_reflection_sites(sh);
  esc_prepare(sh);
  stk_prepare(sh, root);
  pblk_prepare(sh, root);
  sh.rows.root = &root;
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
    IrText uc;
    uc << "(function \"mrbbc_user_call\" (ret void) (params (param %0 \"id\" int)"
       << " (param %1 \"ret\" (ptr (struct \"MV\"))) (param %2 \"argv\" (ptr (struct \"MV\")))"
       << " (param %3 \"blk\" (ptr (struct \"MV\"))) (param %4 \"argc\" long))\n";
    // Program method numbers stay below MRBBC_NATIVE_ID_BASE (mrbrt.h); a native gem's method ids start there.
    if (method_end(sh) > kNativeIdBase)
      throw Refused("refused: the program has more than " + std::to_string(kNativeIdBase) +
                    " methods, the first native method id (mrbrt.h)");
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
    IrText bc;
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
  // mrbbc_native_user_call_kw. Only the lowered code calls it. A module always has it: another module may call one of its
  // methods with keyword arguments (the World passes those here).
  if (g_module_mode) sh.user_call_kw = true;
  if (sh.user_call_kw) {
    IrText uc;
    uc << "(function \"mrbbc_user_call_kw\" (ret void) (params (param %0 \"id\" int)"
       << " (param %1 \"ret\" (ptr (struct \"MV\"))) (param %2 \"argv\" (ptr (struct \"MV\")))"
       << " (param %3 \"blk\" (ptr (struct \"MV\"))) (param %4 \"argc\" long) (param %5 \"kw\" long))\n";
    // the methods take the count and the flag in one word (kMethodParams)
    uc << "  (let %6 long (wshl long %4 (const int 2)))\n  (let %7 long (or long %6 %5))\n";
    // split in halves, as mrbbc_user_call's branches are
    int temp = 8;
    std::function<void(std::size_t, std::size_t)> split = [&](std::size_t lo, std::size_t hi) {
      if (options.flat_dispatch || hi - lo <= 4) {
        for (std::size_t m = lo; m < hi; ++m) {
          const std::string hit = "%" + std::to_string(temp++);
          uc << "  (let " << hit << " bool (eq int %0 (const int " << m << ")))\n";
          uc << "  (if " << hit << " (then " << method_call(sh, static_cast<int>(m), "%2", "%1 %2 %3 %7") << " (return)))\n";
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
  if (sh.shared_init) {
    IrText out;
    out << "(function \"mrbbc_shared_init\" (ret int)"
        << " (params (param %0 \"ret\" (ptr (struct \"MV\"))) (param %1 \"argv\" (ptr (struct \"MV\")))"
        << " (param %2 \"argc\" long) (param %3 \"kw\" long))\n"
        << "  (slot \"nil\" (struct \"MV\") " << kV() << " " << kAlign() << ")\n"
        << (word_layout() ? "  (store " + wty() + " $\"nil\" " + wconst(word_of_tag(kTagNil)) + ")\n"
                          : "  (store unsigned_char $\"nil\" (const unsigned_char " + num(kTagNil) + "))\n")
        << "  (let %4 int (call int &\"mrbbc_find_init\" %1 %2 %3))\n"
        << "  (let %5 bool (lt.s int (const int -1) %4))\n"
        << "  (if %5 (then (eval (call void &\"mrbbc_user_call_kw\" %4 %0 %1 $\"nil\" %2 %3))))\n"
        << "  (let %6 bool (call bool &\"mrbbc_unwinding\"))\n"
        << "  (let %7 int (const int 0))\n"
        << "  (let %8 int (const int 1))\n"
        << "  (if %6 (then (set %7 %8)))\n"
        << "  (return %7))\n";
    if (sh.new_site) {
      out << "(function \"mrbbc_new_site\" (ret int) (params (param %0 \"at\" (ptr (struct \"MV\")))"
          << " (param %1 \"ret\" (ptr (struct \"MV\"))) (param %2 \"argc\" long))\n"
          << "  (let %3 int (call int &\"mrbbc_new_make\" %0 %2))\n"
          << "  (let %4 bool (ne int %3 (const int 0)))\n"
          << "  (if %4 (then (return (const int 0))))\n"
          << "  (let %5 int (call int &\"mrbbc_shared_init\" %1 %0 %2 (const long 0)))\n"
          << "  (return %5))\n";
    }
    sh.functions += out.str();
  }
  const std::string fc_sym_ty = sym_send_fn("") == "_i" ? "int" : "(ptr (const char))";
  if (sh.find_and_call || sh.find_and_call_nb) {
    // what the finder word asks for when no method is found: nothing, or one of the raises
    IrText fc;
    fc << "(function \"mrbbc_find_fail\" (ret void) (params (param %0 \"finder\" long)"
       << " (param %1 \"dst\" (ptr (struct \"MV\"))) (param %2 \"sym\" " << fc_sym_ty << "))\n"
       << "  (let %14 long (and long %0 (const long 6)))\n"
       << "  (let %15 bool (eq long %14 (const long 2)))\n"
       << "  (if %15 (then (eval (call void &\"" << sym_send_fn("mrbbc_no_method") << "\" %1 %2))))\n"
       << "  (let %16 bool (eq long %14 (const long 4)))\n"
       << "  (if %16 (then (eval (call void &\"" << sym_send_fn("mrbbc_send_fail") << "\" %1 %2 (const int 0)))))\n"
       << "  (let %17 bool (eq long %14 (const long 6)))\n"
       << "  (if %17 (then (eval (call void &\"" << sym_send_fn("mrbbc_send_fail") << "\" %1 %2 (const int 1)))))\n"
       << "  (return))\n";
    sh.functions += fc.str();
  }
  if (sh.find_and_call) {
    IrText fc;
    fc << "(function \"mrbbc_find_and_call\" (ret int) (params (param %0 \"finder\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"blk\" (ptr (struct \"MV\")))"
       << " (param %5 \"sym\" " << fc_sym_ty << ") (param %6 \"argc\" long) (param %7 \"kw\" long))\n"
       // the finder (0 any, 1 an explicit receiver's, else self's) through the runtime's send cache (mrbbc_find_shared)
       << "  (let %8 long (and long %0 (const long 9)))\n"
       << "  (let %10 int (call int &\"" << sym_send_fn("mrbbc_find_shared") << "\" %8 %1 %3 %5 %6 %7))\n"
       << "  (let %13 bool (ne int %10 (const int -1)))\n"
       << "  (if %13 (then\n"
       << "    (eval (call void &\"mrbbc_user_call_kw\" %10 %2 %3 %4 %6 %7))\n"
       << "  ) (else\n"
       << "    (eval (call void &\"mrbbc_find_fail\" %0 %2 %5))\n"
       << "  ))\n"
       << "  (return %10))\n";
    sh.functions += fc.str();
  }
  if (g_thread_state && g_rt_direct) {
    // (mrbrt.h: these are RT_TLS in a runtime with threads; a plain load of one would not link)
    const std::string pb = std::to_string(g_pointer_bytes);
    sh.data << "(global \"mrbbc_rt_gc_top\" (ptr unsigned_char) " << pb << " " << pb << " (thread) (extern))\n"
            << "(global \"mrbbc_rt_alias_owner\" (ptr unsigned_char) " << pb << " " << pb << " (thread) (extern))\n"
            << "(global \"mrbbc_rt_unwind_pending\" int 4 4 (thread) (extern))\n"
            << "(global \"mrbbc_rt_fret_req\" long 8 8 (thread) (extern))\n"
            << "(global \"mrbbc_rt_fret_given\" long 8 8 (thread) (extern))\n"
            << "(global \"mrbbc_rt_fret_d\" double 8 8 (thread) (extern))\n"
            << "(global \"mrbbc_rt_esc_epoch\" long 8 8 (thread) (extern))\n";
  }
  if (sh.find_and_call_guard || sh.loaded_used) sh.data << "(global \"mrbbc_loaded\" (array 1 char) 1 1 (static) (init (zero 0 1)))\n";
  if (sh.find_and_call_guard) {
    // the guarded sends' one body (guard_call): the row's method, or the shared find-and-call
    IrText fc;
    const std::size_t pb = static_cast<std::size_t>(g_pointer_bytes);
    fc << "(function \"mrbbc_find_and_call_guard\" (ret int) (params (param %0 \"at\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\"))))\n"
       << "  (slot \"nilb\" (struct \"MV\") " << kV() << " " << kV() << ")\n"
       << (word_layout() ? "  (store " + wty() + " $\"nilb\" " + wconst(word_of_tag(kTagNil)) + ")\n"
                         : "  (store unsigned_char $\"nilb\" (const unsigned_char " + num(kTagNil) + "))\n")
       << "  (let %21 (ptr (const char)) (offset @\"mrbbc_goffs\" 0))\n"
       << "  (let %22 long (call long &\"mrbbc_guard_off\" %21 %0))\n"
       << "  (let %3 (ptr (const char)) (offset @\"mrbbc_garms\" %22))\n"
       << "  (let %23 (ptr (const char)) (offset @\"mrbbc_gmetas\" 0))\n"
       << "  (let %17 (ptr (ptr char)) (offset @\"mrbbc_gnames\" 0))\n"
       << "  (let %4 (ptr char) (offset @\"mrbbc_loaded\" 0))\n"
       << "  (let %5 int (call int &\"mrbbc_guard_run\" %3 %17 %4 %2))\n"
       << "  (let %7 long (call long &\"mrbbc_guard_meta\" %3 %23))\n"
       << "  (let %6 bool (eq int %5 (const int -1)))\n"
       << "  (if %6 (then\n"
       << (fc_sym_ty == "int" ? "    (let %18 int (call int &\"mrbbc_guard_selector\" %3))\n"
                              : "    (let %18 (ptr (const char)) (call (ptr (const char)) &\"mrbbc_guard_selector_str\" %3 %17))\n")
       << "    (let %19 int (call int &\"mrbbc_find_and_call_nb\" %7 %1 %2 %2 %18))\n"
       << "    (return %19)))\n"
       << "  (let %20 bool (lt.s int (const int -1) %5))\n"
       << "  (if %20 (then\n"
       << "    (let %8 long (cshr long %7 (const int 6)))\n"
       << "    (let %9 long (and long %8 (const long 15)))\n"
       << "    (eval (call void &\"mrbbc_user_call_kw\" %5 %2 %2 $\"nilb\" %9 (const long 0)))))\n"
       << "  (let %10 int (const int 0))\n"
       << "  (let %11 long (and long %7 (const long 1024)))\n"
       << "  (let %12 bool (ne long %11 (const long 0)))\n"
       << "  (if %12 (then\n"
       << "    (let %13 bool (call bool &\"mrbbc_unwinding\"))\n"
       << "    (let %14 int (const int 1))\n"
       << "    (if %13 (then (set %10 %14)))))\n"
       << "  (return %10))\n";
    sh.functions += fc.str();
    const std::size_t count = sh.guard_names.size();
    sh.data << "(global \"mrbbc_gnames\" (const (array " << count << " (ptr char))) " << count * pb << " " << pb << " (static) (init";
    for (std::size_t k = 0; k < count; ++k) sh.data << " (addr " << k * pb << " (ptr char) @\"" << sh.guard_names[k] << "\" 0)";
    sh.data << "))\n";
  }
  if (sh.find_and_call_nb) {
    IrText fc;
    fc << "(function \"mrbbc_find_and_call_nb\" (ret int) (params (param %0 \"meta\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"sym\" " << fc_sym_ty << "))\n"
       << "  (slot \"nilb\" (struct \"MV\") " << kV() << " " << kV() << ")\n"
       // nil: the word of nil in the word layouts (of the layout's width), the tag byte kTagNil in the 16-byte one
       << (word_layout() ? "  (store " + wty() + " $\"nilb\" " + wconst(word_of_tag(kTagNil)) + ")\n"
                         : "  (store unsigned_char $\"nilb\" (const unsigned_char " + num(kTagNil) + "))\n")
       << "  (let %5 long (and long %0 (const long 15)))\n"
       << "  (let %6 long (cshr long %0 (const int 6)))\n"
       << "  (let %7 long (and long %6 (const long 15)))\n"
       << "  (let %8 long (cshr long %0 (const int 4)))\n"
       << "  (let %9 long (and long %8 (const long 3)))\n"
       // mrbbc_find_and_call's found case in place (most sends take this path); its other cases are the call's
       << "  (let %25 long (and long %5 (const long 9)))\n"
       << "  (let %10 int (call int &\"" << sym_send_fn("mrbbc_find_shared") << "\" %25 %1 %3 %4 %7 %9))\n"
       << "  (let %26 bool (ne int %10 (const int -1)))\n"
       << "  (if %26 (then\n"
       << "    (eval (call void &\"mrbbc_user_call_kw\" %10 %2 %3 $\"nilb\" %7 %9))\n"
       << "  ) (else (eval (call void &\"mrbbc_find_fail\" %5 %2 %4))))\n"
       // NB_SEND0 (bit 11): no method found runs the builtin (meta >> 12) of dst into dst
       << "  (let %16 long (and long %0 (const long 2048)))\n"
       << "  (let %17 bool (ne long %16 (const long 0)))\n"
       << "  (if %17 (then\n"
       << "    (let %18 bool (lt.s int %10 (const int 0)))\n"
       << "    (if %18 (then\n"
       << "      (let %19 long (cshr long %0 (const int 12)))\n"
       << "      (eval (call void &\"mrbbc_send0\" %2 %2 %19))))))\n"
       // NB_UNWIND (bit 10): the result is whether an exit is pending, not the method found. NB_FOUND (bit 12 without
       // NB_SEND0, whose builtin is in bits 12 and up): no method found is -1.
       << "  (let %11 long (and long %0 (const long 1024)))\n"
       << "  (let %12 bool (ne long %11 (const long 0)))\n"
       << "  (if %12 (then\n"
       << "    (let %13 bool (call bool &\"mrbbc_unwinding\"))\n"
       << "    (let %14 int (const int 0))\n"
       << "    (let %15 int (const int 1))\n"
       << "    (if %13 (then (set %14 %15)) (else\n"
       << "      (let %20 long (and long %0 (const long 6144)))\n"
       << "      (let %21 bool (eq long %20 (const long 4096)))\n"
       << "      (let %22 bool (lt.s int %10 (const int 0)))\n"
       << "      (let %24 int (const int -1))\n"
       << "      (if %21 (then (if %22 (then (set %14 %24)))))))\n"
       << "    (return %14)))\n"
       << "  (return %10))\n";
    sh.functions += fc.str();
  }
  if (sh.find_and_call_nb4) {
    IrText fc;
    fc << "(function \"mrbbc_find_and_call_nb4\" (ret int) (params (param %0 \"meta\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"sym\" " << fc_sym_ty << "))\n"
       << "  (let %4 int (call int &\"mrbbc_find_and_call_nb\" %0 %1 %2 %2 %3))\n"
       << "  (return %4))\n";
    sh.functions += fc.str();
  }
  for (const auto &fn : sh.iter_site_fns) sh.functions += fn.second;
  if (sh.find_and_call_blk) {
    IrText fc;
    fc << "(function \"mrbbc_find_and_call_blk\" (ret int) (params (param %0 \"meta\" long)"
       << " (param %1 \"self\" (ptr (struct \"MV\"))) (param %2 \"dst\" (ptr (struct \"MV\")))"
       << " (param %3 \"argv\" (ptr (struct \"MV\"))) (param %4 \"blk\" (ptr (struct \"MV\")))"
       << " (param %5 \"sym\" " << fc_sym_ty << "))\n"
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
  // (a class of the program with an attr_accessor of its own makes every call of that name a lookup, whose miss is the runtime's)
  if (sh.dyn_attr_send || own_attr_call(sh)) dyn_attr_ids(sh);
  if (sh.param_shapes) param_shapes_data(sh);
  yield_only_data(sh);
  if (sh.sinit_used && g_no_sym_names) {
    for (const auto &e : sh.sinits) {
      for (const std::string &name : e.second.names) sym_id_register(sh, name);
    }
  }
  // (static names first: the def names it adds become ROM symbols too; number_sym_ids's call still goes first in mrb_irep_0)
  // only mrbbc_find_dyn reads mrbbc_static_names (static_dyn_check in mrbrt.c)
  if (g_static_dyn_sends && !g_no_sym_names && sh.functions.find("&\"mrbbc_find_dyn") != std::string::npos)
    static_names_table(sh);
  // (the facts of a program with computed sends rely on the runtime's refusals: flow_refusal)
  if (g_flow.on && !g_flow.send_sites.empty()) send_guard_table(sh);
  if (!options.module_mode && !options.no_const_final && sh.functions.find("&\"mrbbc_end_boot\"") == std::string::npos)
    consts_final_call(sh);
  if (!options.module_mode && options.value_bytes == 8) flonum_abi_call(sh);
  if (sh.static_mixins) forbid_dynamic_mixins(sh);
  definition_hooks(sh);
  if (!g_core_first_natives.empty()) check_core_natives(sh);
  core_redef_runtime(sh);
  if (!g_binding.native_cells.empty()) init_native_class_words(sh);
  // ObjectSpace.each_object: every object goes on the runtime's list from the start (mrbbc_list_all_objects)
  if (sh.functions.find("&\"mrbbc_each_object\"") != std::string::npos) list_all_objects(sh);
  if (g_strip_symtab && g_no_sym_names) keep_listed_method_names(sh, module.root());
  if (g_strip_symtab && g_no_sym_names) keep_runtime_names(sh, module.root());
  if (!sh.sym_id_items.empty()) number_sym_ids(sh);
  sym_cells_fill(sh);
  if (!options.sym_map.empty()) {
    std::ofstream out(options.sym_map);
    if (!out) throw std::runtime_error("cannot write " + options.sym_map);
    std::vector<const std::string *> by_id(sh.symtab_at.size(), nullptr);
    for (const auto &[item, id] : sh.symtab_at) {
      if (id < by_id.size()) by_id[id] = &item;
    }
    for (std::size_t i = 0; i < by_id.size(); ++i) {
      if (by_id[i] != nullptr) out << i << '\t' << *by_id[i] << '\n';
    }
  }
  guard_rows_data(sh);
  if (sh.sinit_used) esc_sinit_data(sh);
  if (!sh.symtab_at.empty()) const_rom_data(sh, root);
  emit_name_items(sh, "mrbbc_litnames", sh.lit_names);
  sh.functions += g_fe_text;  // (FAST_ENTRY's functions, which name class words too)
  class_cells_data(sh);
  def_rom_fold(sh);
  // with the symbol table, a def's name is its two-byte index there, after its info (mrbrt.c's MRun): no table of addresses
  // (not in module mode: the modules share the runtime's one symbol table). --def-rows3: the index and a byte into pal
  bool def_idx = !g_module_mode && !sh.def_names.empty() && !sh.symtab_at.empty() && sh.symtab_at.size() <= 65535;
  for (const std::string &item : sh.def_names) def_idx = def_idx && sh.symtab_at.count(item) != 0;
  // --def-rows3: info: the rows; pal: the distinct (flags, min, max); segs: (first row, its method number) of each run of
  // rows whose method numbers follow one another
  std::string info, pal, segs;
  bool rows3 = def_idx && g_def_rows3;
  if (rows3) {
    std::map<std::string, int> pal_at;
    unsigned next_id = 0;
    for (std::size_t i = 0; i < sh.def_names.size(); ++i) {
      const std::size_t k = sh.symtab_at.at(sh.def_names[i]);
      const unsigned w = static_cast<unsigned char>(sh.def_info[4 * i]) |
                         static_cast<unsigned char>(sh.def_info[4 * i + 1]) << 8;
      const unsigned id = w & 0x3fff;
      std::string key(1, static_cast<char>(w >> 14));
      key += sh.def_info.substr(4 * i + 2, 2);
      auto it = pal_at.find(key);
      if (it == pal_at.end()) {
        it = pal_at.emplace(key, static_cast<int>(pal_at.size())).first;
        pal += key;
      }
      if (it->second > 255 || i > 0xffff) throw std::runtime_error("--def-rows3: too many defs or distinct arities");
      info += static_cast<char>(k & 0xff);
      info += static_cast<char>(k >> 8);
      info += static_cast<char>(it->second);
      if (i == 0 || id != next_id) {
        for (const unsigned v : {static_cast<unsigned>(i), id}) {
          segs += static_cast<char>(v & 0xff);
          segs += static_cast<char>(v >> 8);
        }
      }
      next_id = id + 1;
    }
  } else if (def_idx) {
    for (std::size_t i = 0; i < sh.def_names.size(); ++i) {
      const std::size_t k = sh.symtab_at.at(sh.def_names[i]);
      info += sh.def_info.substr(4 * i, 4);
      info += static_cast<char>(k & 0xff);
      info += static_cast<char>(k >> 8);
    }
  }
  if (def_idx) {
    const std::string op = "@\"mrbbc_defn\"";
    std::string &t = sh.functions;
    replace_all(t, op, "(const long 0)");
    add_data(sh, "mrbbc_defi", info);
    if (rows3) {
      add_data(sh, "mrbbc_defp", pal);
      add_data(sh, "mrbbc_defs", segs);
      // before the first def table call
      std::size_t body = t.find("(function \"mrb_irep_0\" ");
      if (body == std::string::npos) throw std::runtime_error("--def-rows3: the module has no mrb_irep_0");
      body = t.find('\n', body) + 1;
      // (after the slots and the symbol table's own init)
      const std::string symtab = "  (eval (call void &\"mrbbc_symtab";
      while (t.compare(body, 8, "  (slot ") == 0 || t.compare(body, symtab.size(), symtab) == 0) body = t.find('\n', body) + 1;
      t.insert(body, "  (eval (call void &\"mrbbc_def_compact\" @\"mrbbc_defi\" @\"mrbbc_defp\" @\"mrbbc_defs\" (const long " +
                         std::to_string(segs.size() / 4) + ")))\n");
    }
  } else {
    emit_name_items(sh, "mrbbc_defn", sh.def_names);
    if (!sh.def_names.empty()) add_data(sh, "mrbbc_defi", sh.def_info);
  }
  ivar_layout_tables(sh);
  def_rom_data(sh, root, def_idx);
  emit_entry_points(sh, options);
  emit_i64_exports(sh, options);
  check_dropped_names(sh);
  if (options.world_enter) sh.functions = world_enter_hooks(sh.functions);
  sh.functions = pack_method_calls(sh.functions);
  sh.functions = fold_direct_unwind(sh.functions);
  if (options.direct_static_sends) std::fprintf(stderr, "direct_static_sends: %zu sends bound direct\n", g_direct_sites.size());
  if (options.direct_static_sends) std::fprintf(stderr, "verified_direct: %zu self calls bound behind a lookup check\n", g_verified_sites.size());
  if (!g_attr_link.classes.empty())
    std::fprintf(stderr, "attr_link: %zu of them predicted from the attribute link%s\n", g_attr_link_sites.size(),
                 sh.um_plain ? "" : " (UM_PLAIN is off: no define_method of a value with an instance_method in the program)");
  if (!g_coverage_map.empty()) {
    std::ofstream cov_out(g_coverage_map);
    if (!cov_out) throw std::runtime_error("cannot write " + g_coverage_map);
    for (std::size_t i = 0; i < g_cov_order.size(); ++i) {
      cov_out << i << '\t' << g_cov_order[i].first << '\t' << g_cov_order[i].second << '\n';
    }
  }
  if (std::getenv("MRBBC_FLOW_STATS") != nullptr) std::fprintf(stderr, "call_inline: %ld calls inlined\n", g_inline_sites);
  IrText out;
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
  for (const mrb::Insn &in : decode_lowered(irep)) {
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
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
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

namespace {
// The constants a `class << OBJ` body and the defs and blocks in it name `names`: renamed to names[x], a symbol appended to
// the irep and patched into the instruction (a nested class body keeps its own).
void rename_constants(mrb::Irep &irep, const std::map<std::string, std::string> &names) {
  std::set<std::size_t> nested;
  for (const mrb::Insn &in : decode_lowered(irep)) {
    if (in.op == mrb::OP_EXEC) nested.insert(in.args[1]);
    if (in.op != mrb::OP_GETCONST && in.op != mrb::OP_SETCONST) continue;
    const auto it = names.find(sym_at(irep, in.args[1], in.pc));
    if (it == names.end()) continue;
    std::size_t at = 0;
    while (at < irep.syms.size() && irep.syms[at] != it->second) ++at;
    if (at == irep.syms.size()) {
      irep.syms.push_back(it->second);
      irep.sym_null.push_back(false);
    }
    if (at > 0xff || in.pc + 2 >= irep.iseq.size() || irep.iseq[in.pc] != in.op)
      throw Refused("refused: the constants of a class << body of an object are past the lowering's reach");
    irep.iseq[in.pc + 2] = static_cast<std::uint8_t>(at);
  }
  for (std::size_t r = 0; r < irep.reps.size(); ++r)
    if (nested.count(r) == 0) rename_constants(irep.reps[r], names);
}

// `OBJ = ...; class << OBJ` in a body that runs once (the main program or a class or module body), as tmpdir's RANDOM: the
// constants the body sets are its singleton class's, which only it and its defs and blocks see. An object's singleton class
// keeps no constants at run time, so each is renamed to a name of the site's own, a constant of Object.
void scope_singleton_constants(mrb::Irep &irep, unsigned &site) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  std::set<std::string> made;  // the constants this body set before
  for (std::size_t i = 0; i < insns.size(); ++i) {
    const mrb::Insn &in = insns[i];
    if (in.op == mrb::OP_SETCONST) made.insert(sym_at(irep, in.args[1], in.pc));
    if (in.op != mrb::OP_EXEC || in.args[1] >= irep.reps.size()) continue;
    mrb::Irep &body = irep.reps[in.args[1]];
    scope_singleton_constants(body, site);
    const std::size_t at = before(insns, i);
    if (at == 0 || at >= insns.size() || insns[at].op != mrb::OP_SCLASS || insns[at - 1].op != mrb::OP_GETCONST ||
        insns[at - 1].args[0] != in.args[0] || made.count(sym_at(irep, insns[at - 1].args[1], insns[at - 1].pc)) == 0)
      continue;
    std::map<std::string, std::string> names;
    const std::string mark = "#" + std::to_string(++site);
    for (const mrb::Insn &s : decode_lowered(body))
      if (s.op == mrb::OP_SETCONST) names[sym_at(body, s.args[1], s.pc)] = sym_at(body, s.args[1], s.pc) + mark;
    if (!names.empty()) rename_constants(body, names);
  }
}
}  // namespace

void scope_object_singleton_constants(mrb::Module &module) {
  unsigned site = 0;
  scope_singleton_constants(module.root(), site);
}

namespace {
// The operands of an instruction that name a register, a bit each.
unsigned register_operands(int op) {
  switch (op) {
    case mrb::OP_NOP: case mrb::OP_JMP: case mrb::OP_JMPUW: case mrb::OP_CALL: case mrb::OP_ENTER: case mrb::OP_KEYEND:
    case mrb::OP_RETSELF: case mrb::OP_RETNIL: case mrb::OP_RETTRUE: case mrb::OP_RETFALSE: case mrb::OP_ALIAS:
    case mrb::OP_UNDEF: case mrb::OP_DEBUG: case mrb::OP_ERR: case mrb::OP_EXT1: case mrb::OP_EXT2: case mrb::OP_EXT3:
    case mrb::OP_STOP:
      return 0;
    case mrb::OP_MOVE: case mrb::OP_RESCUE: case mrb::OP_GETIDX0: case mrb::OP_ADDILV: case mrb::OP_SUBILV:
    case mrb::OP_ARRAY2: case mrb::OP_AREF: case mrb::OP_ASET:
      return 3;
    default:
      return 1;
  }
}

// `def f = expr` (no parentheses) declares no local for the method's block, though super and the blocks below read R(1) for it:
// its temporaries move up by one, which is the bytecode of `def f() = expr`.
void reserve_block_register(mrb::Irep &irep) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  if (irep.nlocals == 1 && !insns.empty() && insns[0].op == mrb::OP_ENTER && insns[0].args[0] == 0) {
    for (std::size_t i = 0; i < insns.size(); ++i) {
      const mrb::Insn &in = insns[i];
      // (the MOVE of R(1) to the block register of the super after it: the block, not a temporary)
      const bool block = in.op == mrb::OP_MOVE && in.args[1] == 1 && i + 1 < insns.size() &&
                         insns[i + 1].op == mrb::OP_SUPER &&
                         in.args[0] == block_reg(insns[i + 1].args[0], insns[i + 1].args[1] & 0x0f, insns[i + 1].args[1] >> 4);
      const unsigned regs = register_operands(in.op);
      std::size_t at = in.pc + 1;
      for (unsigned k = 0; k < 2 && (regs >> k) != 0; ++k) {
        const bool wide = in.ext == 3 || in.ext == static_cast<int>(k) + 1;
        const std::uint32_t r = in.args.at(k);
        if (r != 0 && !(block && k == 1)) {
          if (r + 1 > (wide ? 0xffffu : 0xffu))
            throw Refused("refused: a def without parentheses of this many registers is not lowered yet");
          if (wide) irep.iseq.at(at) = static_cast<std::uint8_t>((r + 1) >> 8);
          irep.iseq.at(at + (wide ? 1 : 0)) = static_cast<std::uint8_t>(r + 1);
        }
        at += wide ? 2 : 1;
      }
    }
    irep.nlocals = 2;
    irep.nregs += 1;
    if (irep.has_lv) irep.lv.insert(irep.lv.begin(), "");
  }
  for (mrb::Irep &child : irep.reps) reserve_block_register(child);
}

// A zsuper of a method with keywords: codegen.c clears the block that ARGARY puts in R[a+2] (a LOADNIL right after it).
void keep_zsuper_blocks(mrb::Irep &irep) {
  const std::vector<mrb::Insn> &insns = decode_lowered(irep);
  for (std::size_t i = 0; i + 1 < insns.size(); ++i) {
    if (insns[i].op != mrb::OP_ARGARY || ((insns[i].args[1] >> 4) & 1) == 0) continue;
    std::size_t j = i + 1;
    while (j + 1 < insns.size() && ext_prefix(insns[j])) ++j;
    if (insns[j].op != mrb::OP_LOADNIL || insns[j].args[0] != insns[i].args[0] + 2) continue;
    for (std::size_t pc = insns[i + 1].pc; pc < insns[j].pc + insns[j].len; ++pc)
      irep.iseq.at(pc) = static_cast<std::uint8_t>(mrb::OP_NOP);
  }
  for (mrb::Irep &child : irep.reps) keep_zsuper_blocks(child);
}
}  // namespace

void repair_super_blocks(mrb::Module &module) {
  reserve_block_register(module.root());
  keep_zsuper_blocks(module.root());
}

std::size_t kernel_calls_as_self_calls(mrb::Module &module) {
  std::set<std::string> defined;
  bool kernel_made = false;
  kernel_scan(module.root(), defined, kernel_made);
  return kernel_made ? 0 : kernel_rewrite(module.root(), defined);
}

}  // namespace mrbbc
