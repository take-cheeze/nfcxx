// Path B's own x86-64 code generator (docs/notes/pathb-cg.md): the IL's functions in SSA form, and the machine code's form.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cg {

// Input that is not the IL, or that no machine can have; AT: where, when it is known.
struct Error {
  std::string why;
  const char *at;
  explicit Error(std::string w, const char *a = nullptr) : why(std::move(w)), at(a) {}
};

enum Cls : uint8_t { W, L, S, D, X, Y, Z, None };   // X: 16 bytes in an SSE register (block copies, vectors); Y: 32 of them (Options::avx); Z: 64 (zmm)
inline bool isfp(uint8_t c) { return c >= S; }

// The operands of an instruction: 0 none, > 0 a temporary, < 0 the constant ~r of the function.
using Ref = int32_t;

struct Con {
  int32_t sym = -1;      // a symbol (Module::syms), or -1: a number (a float's bits)
  bool ext = false, thread = false;
  int64_t v = 0;         // the number, or what is added to the symbol
  bool operator==(const Con &o) const { return sym == o.sym && ext == o.ext && thread == o.thread && v == o.v; }
};

enum Op : uint8_t {
  Nop, Add, Sub, Neg, Div, Rem, Udiv, Urem, Mul, And, Or, Xor, Sar, Shr, Shl,
  Cmp,                   // cc, acls
  Store,                 // size: a the value, b the address
  Load,                  // size, sign: a the address
  Ext,                   // size, sign: a
  Exts, Truncd, Ftosi, Ftoui, Sitof, Uitof,   // acls: the argument's class
  Cast, Copy, Alloc, Call, Blit, Xadd, Cmpxchg0, Cmpxchg1, Mulh,
  Bsf,                   // x86-64: the number of the lowest bit that is set in a, which is not 0
  Vastart,               // a: the va_list
  Vload,                 // a volatile load: made once and in its place, also when nothing uses it
  Ehptr, Ehsel,          // the exception and the selector that a landing pad is entered with
  Callhi, Rethi,         // ia32: the high half of the result of the call a (its low half), and of what the function returns
  Select,                // aux (a Ref): the condition; a when it is not 0, else b
  Tlv,                   // the address of the thread-local variable aux (Module::syms), which Apple's systems have a function for
  Vec,                   // cc: a VOp, acls: what the lanes are, aux: a count or an order; size: how many (0: as many as 16 bytes have; RVV)
  Maskload, Maskstore,   // AVX, RVV: the elements (of size bytes) at a (at b, of the vector a) whose lane of the mask b (aux) has its high bit
                         // (RVV: acls lanes; without a mask, each second element from there on)
  Fpw,                   // csky: cc: a FpOp on the bits of floats, which are words here (soften)
  Rol,                   // x86-64: rotate left by constant
  Fsqrt, Fmin, Fmax,     // x86-64: of S or D; min, max: a < b ? a : b, a > b ? a : b (b where one is a NaN)
  Fround,                // x86-64, SSE4.1: a rounded to an integral value; cc: the mode (4 the current one, 9 down, 10 up, 11 to zero)
  Fma,                   // x86-64, FMA: a * b + aux, rounded once (--fma, -ffp-contract=fast); opt.cpp's contract_fma
};
// The operations on vectors (classes X, Y and Z).
enum VOp : uint8_t {
  VAdd, VSub, VMul, VDiv, VAnd, VAndn, VOr, VXor, VShl, VShr, VSar, VEq, VGt,   // VMul of w: the products of the lanes 0 and 2, as l (aux 1: with a sign, AVX)
  VUnpk,                 // the first lanes of a and b in turn (aux: their bytes; + 16: the last ones; a Y: of each half)
  VBcast, VShuf, VLow,   // of a scalar; of a; the lane 0 as a scalar
  VConst,                // a and b: its halves, or those of both halves of a Y
  VMull,                 // AVX: the products of all lanes of w
  VHalf, VPair,          // AVX: a half of a Y as an X (aux: 1 the high one); a Y of two X
  VPack,                 // the lanes of a, then of b, with half the bytes (aux: 0 of w, signed; 1 AVX: of w, unsigned; 2 of h, unsigned)
  VMovx,                 // AVX: the first lanes of a, longer: of h, w or l (aux: the bytes of one of a; + 16: signed)
  VShuf2,                // shufps: two lanes of a, two of b
  VPermq, VPerm2,        // AVX: the l lanes of a Y in the order aux; two halves of a and b
  VCmpf,                 // cmpps, cmppd: aux the condition
  VCvt,                  // aux: 0 w to d, 1 w to s, 2 d to w, 3 s to w, 4 s to d, 5 d to s (+ 16: a is a Y)
  VMaskload, VMaskstore, // (of the selection: Maskload, Maskstore)
  VMulh,                 // the high halves of the products of h (aux 1: without a sign)
  VSqrt, VFminmax,       // of floats, as Fsqrt, Fmin (aux 0) and Fmax (1)
  VMinmax,               // the larger lanes (aux 0), the smaller ones (1), or the same without a sign (2, 3)
  // RVV, which has VMovx, VMull and VMinmax as well (VGt: aux 1: without a sign)
  VNarrow,               // the lanes of a with half the bytes, which acls is
  VTurn,                 // the lanes of a the other way round
  VSlide,                // the lanes of a from the one of number aux on
  VRound,                // as Fround (aux: the mode)
  VShufb,                // AVX: the bytes of a at the places that b says, 0 where the top bit of b's is set (pshufb, on an X; or on each half of a Y)
  VGather,               // AVX2: the 4 bytes at b + 4 * each lane of a (a lane of w with a sign; b: an address)
  VBits,                 // x86-64: the top bits of the 16 bytes of a, as a w (pmovmskb)
  VFma,                  // x86-64, FMA, VEX only: a * b + aux (the addend), as Fma (opt.cpp's contract_vec_fma)
};
enum : uint8_t { LaneB = None + 1, LaneH };   // lanes of one or two bytes (Ins::acls of a Vec)

// The operations of csky's FPU: a comparison's result is 0 or 1; the last four convert between words.
enum FpOp : uint8_t { FpAdd, FpSub, FpMul, FpDiv, FpEq, FpNe, FpLt, FpGe, FpUn, FpOr, FpToi, FpTou, FpOfi, FpOfu };

// Conditions: the codes of the machine's (E = 4 ...), with two for floats that need two flags.
enum Cc : uint8_t { CcO = 0, CcB = 2, CcAE, CcE, CcNE, CcBE, CcA, CcS, CcNS, CcP, CcNP, CcL, CcGE, CcLE, CcG, CcFE, CcFNE };
inline uint8_t invert(uint8_t cc) { return cc ^ 1; }   // (CcFE and CcFNE are a pair as well)

struct Ins {
  uint8_t op = Nop, cls = W;
  uint8_t cc = 0;        // Cmp
  uint8_t acls = W;      // the class of the arguments, where it is not cls
  uint8_t size = 0;      // bytes of a load, store or extension; Alloc: the alignment
  bool sign = false;     // Blit: as Arg::parts; Store: a marker (the IL's `dead`): nothing reads the memory before its next store, and Opt::delay drops this one
  Ref to = 0, a = 0, b = 0;
  int32_t aux = 0;       // Call: Fn::calls, Blit: the size
  int32_t loc = 0;       // the source line (Fn::locs), or 0
};

struct Arg {
  uint8_t cls;
  int32_t type;          // an aggregate (Module::types), or -1; r is then its address
  Ref r;
  int8_t narrow = 0;     // (sb, ub, sh, uh) its bytes, negative when it is signed; 0: those of its class
  bool pair = false;     // ia32: the low half of a long, whose high half is the next one
  bool parts = false;    // an aggregate whose memory was stored 8 bytes at a time before: it is read so too (Opt::parts)
};
// Where an exception goes that leaves a call: on through the function, to a landing pad (Blk::eh), nowhere (std::terminate: the call is
// in no call site), or it is known to throw none.
enum Eh : uint8_t { EhThrough, EhPad, EhTerm, EhNever };

// A landing pad's entry in the tables.
struct Pad {
  bool on = false;                         // its ehpad directive was there
  bool clean = false;                      // it runs cleanups as well
  std::vector<int32_t> act;                // type ids of its clauses, or -K for the K-th of specs
  std::vector<std::vector<int32_t>> specs; // exception specifications (types that may pass)
  std::vector<char> given;                 // which of them were there
};

struct CallInfo {
  uint8_t eh = EhThrough;
  std::vector<Arg> args;
  Ref env = 0;
  bool variadic = false;
  int32_t named = 0;             // of a variadic call: the arguments before the "..."
  int32_t rettype = -1;
};

struct Phi {
  Ref to;
  uint8_t cls;
  std::vector<int32_t> blk;
  std::vector<Ref> arg;
};

enum Jump : uint8_t { Jnone, Jjmp, Jnz, Jtab, Jret, Jhlt };

struct Blk {
  std::vector<Phi> phi;
  std::vector<Ins> ins;
  uint8_t jt = Jnone;
  Ref jarg = 0;
  int32_t loc = 0;               // the jump's
  int32_t s1 = -1, s2 = -1;
  int32_t eh = -1;               // the landing pad of the call that ends the block (split_calls)
  int32_t pad = -1;              // a landing pad: Fn::pads
  std::vector<int32_t> tab, pred;
  int32_t idom = -1, rpo = -1, depth = 0, loop = -1;
  int32_t dpre = 0, dpost = 0;   // the dominator tree's walk
  bool cold = false;
  bool rare = false;             // set by who made the block (tools/pathb-jit: the calls of its counts): build_cfg takes it for cold
  int32_t wide = 0;              // the loop of 32-byte vectors that it is of (vec.cpp), or 0: its instructions are VEX ones
  bool zero = false;             // the last of them: its end clears the high halves of the registers
  template <class F> void succs(F f) const {
    if (s1 >= 0) f(s1);
    if (s2 >= 0 && s2 != s1) f(s2);
    for (int32_t t : tab) f(t);
    if (eh >= 0) f(eh);          // (no jump goes to a landing pad)
  }
};

struct Type {
  std::string name;
  bool dark = false, uni = false;   // uni: a union, or with one in it
  bool huge = false;                // 2 GB or more (size is not right then): no value has it, but Rust's modules name such types
  uint32_t size = 0, align = 1;
  // the classes of its eightbytes when it goes in registers (System V), else inmem
  bool inmem = false;
  uint8_t cls[2] = {None, None};
  struct Leaf { uint32_t off, size; bool fp; };
  std::vector<Leaf> leaves;
};

struct Param {
  uint8_t cls;
  int32_t type;
  Ref r;
  bool env;
  int8_t narrow = 0;     // Arg::narrow
  bool pair = false;     // Arg::pair
};

struct Tmp {
  uint8_t cls = W;
  int32_t blk = -1, ins = -1;    // the definition: ins >= 0 an instruction, -1 a phi or a parameter
  int32_t nuse = 0;
};

struct Fn {
  bool roots = false;      // it calls sqrt for errno's sake (fpmath.cpp)
  std::string name;              // as in the text (with its quotes)
  bool exported = false, variadic = false;
  std::string sec, secflags;
  uint8_t ret = None;
  int32_t rettype = -1;
  std::vector<Param> params;
  std::vector<Blk> blk;          // blk[0]: the entry
  std::vector<int32_t> order;    // the reachable blocks, in reverse postorder
  std::vector<Con> con;
  std::vector<Tmp> tmp;
  std::vector<CallInfo> calls;
  // -g: the lines of its dbgloc directives and their columns. A line is an attribute of the instructions after it, so that
  // it changes no code. locs[0] is none.
  std::vector<std::pair<int32_t, int32_t>> locs{{0, 0}};
  // exception tables: the typeinfo of each type id (from 1; empty: a catch-all), the function's exception specification
  bool ehtab = false, ehnoexc = false;
  bool ehc = false;              // its landing pad is @eh.lp: for the personality of C
  std::vector<Pad> pads;
  std::vector<std::string> ehty;
  std::vector<int32_t> ehspec;
  int file = 0;                  // the number of its source file
  bool leaf = true;
  std::vector<Ref> again;        // temporaries with more than one definition (until make_ssa)
  std::vector<Ref> own;          // allocs whose memory is read and written, between two calls, only through addresses made from them here (the IL's `own`)
  std::unordered_map<int32_t, int64_t> symsize;   // of the symbols that have one (Module::symsize)

  bool isnum(Ref r) const { return r < 0 && con[~r].sym < 0; }
  int64_t num(Ref r) const { return con[~r].v; }
  // (each constant is there once: values computed twice, and comparisons that are made again, are found by the numbers of their operands)
  std::vector<int32_t> contab;   // a hash table of 1 + their numbers
  Ref addcon(const Con &c) {
    if ((con.size() + 1) * 2 > contab.size()) {
      contab.assign(std::max<size_t>(32, contab.size() * 4), 0);
      for (size_t i = 0; i < con.size(); i++) contab[conslot(con[i])] = (int32_t)i + 1;
    }
    int32_t &at = contab[conslot(c)];
    if (!at) con.push_back(c), at = (int32_t)con.size();
    return ~(Ref)(at - 1);
  }
  size_t conslot(const Con &c) const {   // where it is, or could be
    const size_t mask = contab.size() - 1;
    uint64_t h = ((uint64_t)c.v ^ (uint64_t)(uint32_t)c.sym << 32) * 0x9E3779B97F4A7C15ull;
    for (size_t k = (h ^ h >> 32) & mask;; k = (k + 1) & mask)
      if (!contab[k] || con[contab[k] - 1] == c) return k;
  }
  Ref number(int64_t v) {
    Con c;
    c.v = v;
    return addcon(c);
  }
  Ref newtmp(uint8_t cls) {
    tmp.emplace_back();
    tmp.back().cls = cls;
    return (Ref)tmp.size() - 1;
  }
};

struct Options {
  bool unwind = true, pic = false;
  bool nosib = false;            // -S: no tail calls
  bool faults = false;           // -N: the processor makes the null checks that it can
  bool nofp = false;             // -n: no SSE register where the function has no float
  bool abs = false;              // -A: the address of a symbol is an immediate (gcc's kernel model)
  bool vec = false, assoc = false;   // -V, -F: vectorize loops, also sums of floats
  bool avx = false;              // -Y: with vectors of 32 bytes (AVX2)
  bool dispatch = false;         // -Yd: x86-64 ELF: a loop that has vectors of 32 bytes tests __pathb_avx2 (an int that a runtime sets
                                 // where the processor and the system have AVX2) and is the scalar loop without; the others are as with -V
  int32_t avxsym = -1;           // that symbol (Module::syms), which optimize sets for the vectorizer
  bool avx512 = false;           // -Yq: and products and signed shifts of l lanes (AVX-512 DQ and VL: vpmullq, vpsraq)
  bool zmm = false;              // -Yz: loops with 64-bit lanes have vectors of 64 bytes for them (AVX-512, -mprefer-vector-width=512)
  bool zmmbw = false;            // -Yw: and loops of smaller lanes have all their vectors of 64 bytes (AVX-512 BW too)
  bool rvv = false;              // -Y on riscv64: the V extension, 16 bytes of its registers
  bool neon = false;             // -V on arm64: Advanced SIMD, which every processor has; the vectorizer's operations are RVV's
  bool report = false;           // -R: say which loops are vectorized, and why the others are not
  bool fma = false;              // --fma: contract a * b + c into one instruction (opt.cpp's contract_fma)
  bool math = false;             // -M: fmin, fmax and sqrt are the C library's functions
  bool noerrno = false;          // -Me: and nothing reads the errno that sqrt sets
  int unroll = 4;                // --unroll=N: the factor of the scalar pointer-end unroll (opt.cpp), 0 off
  bool schedule = true;          // --no-schedule: no instruction scheduling (opt.cpp's schedule)
  bool optsize = false;          // -z: optimize for code size
  bool fnsec = false;            // -f: each function in a section of its own (ELF), for the linker's --gc-sections and --icf
  bool nocet = false;            // -B: no endbr64 at the start of a function
  uint8_t arch = 0;              // Arch
  bool apple = false;            // arm64_apple and amd64_apple: Mach-O; on arm64, Apple's calling convention
  bool plain = false;            // (with apple, for tools/pathb-jit: no line numbers, and thread-local data without descriptors, whose address stays a constant)
  bool win = false;              // amd64_win: PE, and the calling convention of Windows
  bool ia32 = false;             // i386: words are the only class behind split_longs
  bool code16 = false;           // i386: real mode, whose code has to be small: no aligned loops
  bool regparm = false;          // i386_regparm3: gcc's -mregparm=3
  bool csky = false;             // C-SKY CK803 (ABI v2, little endian): words, no unaligned access
  bool hardfp = false;           // csky_fpu: an FPU for floats, which are in general registers
  bool mips = false;             // mips_psp: the PSP's Allegrex (EABI, little endian): words, floats in the FPU's registers, no unaligned access
  bool rv32 = false;             // RV32 (ILP32): words; the arch is R64's, whose selector and emitter have both widths
  uint8_t flen = 0;              // rv32: the bits of the FPU's registers, 0 (soft float, ilp32), 32 (ilp32f) or 64 (ilp32d)
  bool nomul = false;            // rv32i: no M extension, so products and quotients are libgcc's
  bool words() const { return ia32 || csky || mips || rv32; }
  bool emutls() const { return csky || mips; }   // thread-local variables are libgcc's emulated ones
  uint8_t ptr() const { return words() ? W : L; }   // the class of an address
  int guard = 0;                 // -G: a guard word above the objects of 1 the functions with one, 2 all
};

// Speed vs code-size profitability decision shared by optimization passes.
// speed_gain: estimated uops/cycles saved per execution; size_delta: estimated
// net .text bytes added (<= 0 means code shrinks or stays the same).
struct PassCost {
  int speed_gain;
  int size_delta;
  int depth;
};
inline bool profitable(const Options &opt, PassCost c) {
  if (c.size_delta <= 0) return c.speed_gain >= 0;
  int weight = c.depth <= 0 ? 1 : c.depth == 1 ? 8 : c.depth == 2 ? 64 : 256;
  int benefit = c.speed_gain * weight;
  if (opt.optsize || opt.code16) return c.depth > 0 && benefit >= c.size_delta * 4;
  return benefit * 4 >= c.size_delta;
}

struct Module {
  std::vector<std::string> syms;
  std::vector<Type> types;
  Options opt;
  // The bytes of the variables of this file alone, by their names, and how many came before each (main.cpp's workers read functions in modules of their own: SIZES is the whole file's, of which the first KNOWN came before the function)
  std::unordered_map<std::string, std::pair<int64_t, size_t>> symsize;
  const std::unordered_map<std::string, std::pair<int64_t, size_t>> *sizes = nullptr;
  size_t known = SIZE_MAX;
  int32_t sym(std::string_view s);
  int32_t findtype(std::string_view s) const;   // or -1

 private:
  std::vector<int32_t> hash_;
  void grow();
};

// parse.cpp
struct Input {
  std::string_view text;
  size_t at = 0;                   // what has been read
  const char *fn = nullptr;        // the start of the last function
  std::vector<std::string> files;  // the source files (dbgfile), and the number of the current one
  int file = 0;
};
// Reads up to the end of the next function; false: there is none. DATA gets the text of the data definitions before it.
bool next_function(Module &m, Input &in, std::string &data, Fn &f);

// opt.cpp
void build_cfg(Fn &f);
void make_ssa(Fn &f);
void optimize(Module &m, Fn &f);

// promote.cpp
void promote(Fn &f, uint8_t ptr);       // slots as values

// vval.cpp
bool vector_helper(std::string_view name);     // a helper of an operation on vectors that vector_values knows
bool vector_values(const Module &m, Fn &f);   // x86-64: vectors of 16 bytes in memory as values, before promote
void vector_zeros(Fn &f);
bool vector_tests(Fn &f);                     // x86-64: whether any byte of a vector of flags is set, from their top bits (optimize)

// frame.cpp
void frame(Module &m, Fn &f);         // the allocs that are left: dead stores, and places in the frame
bool returnstwice(const Module &m, const Fn &f, Ref r);

// long.cpp
void split_longs(Module &m, Fn &f);   // of a 32-bit machine
// rv32: whether an aggregate is passed in float registers (ilp32f, ilp32d): one or two numbers, a float among them, each fitting a register
inline int rv32_floats(const Type &t, uint8_t flen) {
  if (!flen || t.dark || t.uni || t.leaves.empty() || t.leaves.size() > 2) return 0;
  bool fp = false;
  for (const Type::Leaf &l : t.leaves) {
    if (l.size > (l.fp ? flen / 8u : 4u)) return 0;
    fp |= l.fp;
  }
  return fp ? (int)t.leaves.size() : 0;
}

// csky-lower.cpp
void libmul(Module &m, Fn &f);        // rv32i: the products and quotients that are left become calls, after the optimizer
void soften(Module &m, Fn &f);        // csky, mips: floats as words (mips: doubles), and what the machine has no instructions for as calls

// vec.cpp
bool heads(Fn &f);                    // makes the head of each loop one block; is there one that was more?
bool vectorize(Fn &f, const Options &opt);
// fpmath.cpp
bool fpmath(const Module &m, Fn &f);

// slp.cpp
bool straight(Fn &f, const Options &opt);

// opt.cpp
void count_uses(Fn &f);

// ---- machine code -------------------------------------------------------------------------------------------------------

// Registers: the integer ones from 0, those of floats and vectors from FP0.
enum Reg : int8_t { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15, NoReg = -1 };
constexpr int8_t FP0 = 32, XMM0 = FP0, V0 = FP0;
inline bool isfreg(int r) { return r >= FP0; }
using RegSet = uint64_t;
constexpr RegSet bit(int r) { return 1ull << r; }
constexpr RegSet bits(int from, int to) { return (2ull << to) - (1ull << from); }

struct Machine {
  uint8_t arch;
  RegSet regs[2];        // what the allocator hands out, by kind
  int count[2];
  RegSet saved;          // of those what a call keeps (of a float register 8 bytes)
  int8_t itmp, ftmp;     // the moves' own; a call's address goes in itmp
  bool amode;            // instructions read and write memory and slots, and store any constant
  RegSet near = 0;       // those with the shorter instructions, taken first, the highest of them before the others
  uint8_t word = 8;      // the bytes of a register
  RegSet byte = 0;       // those whose low byte is a register too, when not all are
  RegSet clobber() const { return (regs[0] | regs[1]) & ~saved; }
};
enum Arch : uint8_t { X64, A64, R64, CK, MP };
constexpr Machine Mx64{X64, {bits(0, 15) & ~(bit(RSP) | bit(RBP) | bit(R11)), bits(FP0, FP0 + 14)}, {13, 15},
                       bit(RBX) | bits(R12, R15), R11, FP0 + 15, true};
// Windows: xmm5 is the moves' own, as a call keeps xmm15 there (and all of the 16 bytes)
constexpr Machine Mw64{X64, {Mx64.regs[0], bits(FP0, FP0 + 15) & ~bit(FP0 + 5)}, {13, 15}, bit(RBX) | bit(RSI) | bit(RDI) | bits(R12, R15) | bits(FP0 + 6, FP0 + 15), R11, FP0 + 5, true};
// 32 bits: no register is the moves' own (31 is none). One between two places is a push and a pop, a cycle of them exchanges.
constexpr Machine Mi32{X64, {bits(0, 7) & ~(bit(RSP) | bit(RBP)), 0}, {6, 0}, bit(RBX) | bit(RSI) | bit(RDI), 31, 31, true, 0, 4, bits(0, 3)};
// (x16 is the moves', x17 the emitter's, x18 the platform's)
constexpr Machine Ma64{A64, {bits(0, 15) | bits(19, 28), bits(FP0, FP0 + 30)}, {26, 31}, bits(19, 28) | bits(FP0 + 8, FP0 + 15), 16, FP0 + 31, false};
// (with vectors: v29 and v30 are the emitter's)
constexpr Machine Ma64v{A64, {Ma64.regs[0], bits(FP0, FP0 + 28)}, {26, 29}, Ma64.saved, 16, FP0 + 31, false};
// (the numbers are the machine's: t4 is the moves', t6 the emitter's, s0 the frame's when sp moves)
constexpr Machine Mr64{R64, {bits(5, 7) | bit(9) | bits(10, 27) | bit(28) | bit(30), bits(FP0, FP0 + 30)}, {24, 31},
                       bit(9) | bits(18, 27) | bits(FP0 + 8, FP0 + 9) | bits(FP0 + 18, FP0 + 27), 29, FP0 + 31, false, bits(8, 15) | bits(FP0 + 8, FP0 + 15)};
// rv32 with an FPU (ilp32f, ilp32d): rv64's float registers beside rv32's integer ones
constexpr Machine Mr32f{R64, {Mr64.regs[0] & ~bit(28), Mr64.regs[1]}, {23, 31}, Mr64.saved, 29, FP0 + 31, false, Mr64.near, 4};
// rv32 has no float registers: the second scratch of the moves is t3
constexpr Machine Mr32{R64, {Mr64.regs[0] & ~bit(28), 0}, {23, 0}, bit(9) | bits(18, 27), 29, 28, false, bits(8, 15), 4};
// (with vectors, which are in the v register of a float register's number: v0 is for masks and v1 the emitter's)
constexpr Machine Mr64v{R64, {Mr64.regs[0], bits(FP0 + 2, FP0 + 30)}, {24, 29}, Mr64.saved, 29, FP0 + 31, false, Mr64.near};

// (r13 is the emitter's, r8 the frame's when sp moves; no register is the moves' own, as with i386)
constexpr Machine Mcsky{CK, {bits(0, 12), 0}, {13, 0}, bits(4, 11), 31, 31, false, 0, 4};
constexpr Machine Mcskyfp{CK, {bits(0, 12) & ~bit(8), 0}, {12, 0}, bits(4, 11), 31, 31, false, 0, 4};
// mips_psp (the numbers are the machine's): $1, $24 and $25 are the emitter's, as $f10 and $f11; $30 is the frame's when sp moves. No register
// is the moves' own, as with csky.
constexpr Machine Mmips{MP, {bits(2, 23) | bit(30), bits(FP0, FP0 + 9) | bits(FP0 + 12, FP0 + 31)}, {23, 30}, bits(16, 23) | bit(30) | bits(FP0 + 20, FP0 + 31), 31, 31, false, 0, 4};
constexpr Machine Mmipsfp{MP, {bits(2, 23), Mmips.regs[1]}, {22, 30}, bits(16, 23) | bits(FP0 + 20, FP0 + 31), 31, 31, false, 0, 4};

enum MOp : uint8_t {
  MMov,        // d = a
  MImm,        // d = imm
  MLea,        // d = &mem
  MLoad,       // d = mem (size, sign; to a register of sz)
  MStore,      // mem = a or imm (size)
  MAlu,        // d = a op (b | imm | mem): sub, and, or, xor, imul, addsd ... (tied: d is a's register, or gets a copy of it)
  MAluMem,     // mem op= a or imm
  MAdd,        // d = a + (b | imm): an addition or an lea
  MShift,      // d = a op (cl | imm)
  MUn,         // d = op a: neg; alu == Bsf: bsf
  MMulImm,     // d = (a | mem) * imm
  MExt,        // d = extended a (size, sign)
  MDiv,        // rax, rdx = a / (b | mem)
  MMulh,       // rdx = the high half of rax * b
  MCmp, MTest, // flags of a, (b | imm | mem)
  MSet,        // d = cc (r64, which has no flags: of the comparison of a and b or imm, of size bytes, afp)
  MCmov,       // d = cc ? b : a (tied)
  MFmov,       // d = the bits of a, between the kinds of registers
  MCvt,        // d = converted a or mem
  MSqrt,
  MRound,      // d = a or mem rounded (imm: the mode)
  MFpw,        // csky: d = alu (a FpOp) of a and b
  MCall,
  MXadd,       // d = [mem], which gets a added (x64: tied); a64, r64: cc 1: d = [mem] of size bytes, 2: [mem] = a
  MCmpxchg,    // d = [mem], which becomes b if it is a
  MCopyBig,    // rep movsq
  MTls,        // d = the address of a thread-local symbol
  MEh,         // d, d2 = the exception and the selector, at the start of a landing pad
  MAlloca,     // rsp -= a or imm; d = the memory that is then free above the outgoing arguments
  MVec,        // d = cc (a VOp) of a and b, or imm
  MXchg,      // the places d and a (registers, or slots) exchange 8 bytes
  MMadd,       // a64: d = mem.base + a * b, or - (alu)
  MBfx,        // a64: d = the size bits of a from imm on, sign: extended
  MGone,       // (one whose value is made where it is read)
  MRet,        // reads the registers of the result (calls)
};

// a64: what is done to the operand b before its use, by imm bits (the extended ones after the extension)
enum Mod : uint8_t { ModNone, ModLsl, ModLsr, ModAsr, ModUxtw, ModSxtw };
enum Alu : uint8_t { AluAdd, AluOr, AluAnd = 4, AluSub, AluXor, AluImul = 8, AluFadd, AluFsub, AluFmul, AluFdiv, AluFmin, AluFmax, AluFxor, AluFand, AluFma };

struct Mem {
  int32_t base = 0, index = 0;   // temporaries, after the allocation registers + 1 (0: none)
  uint8_t scale = 1;
  uint8_t ext = 0;               // a64: the index is the low half of a register: MOp's Mod
  int32_t slot = -1;             // a frame object (MFn::objs)
  int32_t sym = -1;              // Module::syms
  bool thread = false;
  int32_t fcon = -1;             // a float constant of the pool
  int32_t out = -1;              // the outgoing arguments' area
  int64_t disp = 0;
  bool on = false;
};

// r64, csky: a MCmp is the last instruction of its block, whose jump compares its operands (b, imm or 0; afp: alu, a FpOp).
// Before the allocation d, d2, a, b, mem.base and mem.index are temporaries (0: none); after it registers + 1, or for an
// a or b the spill slot n as -(n + 1).
struct MIns {
  uint8_t op, sz = 4;            // sz: the operation's bytes, 4 or 8 (also of S and D)
  uint8_t alu = 0, cc = 0, size = 0;
  bool sign = false, tied = false, comm = false, hasimm = false, early = false;
  bool bmem = false, amem = false, cmem = false;   // b, a or c may be a spill slot
  bool memfirst = false;             // MCmp, MTest: mem is the first operand, not the second
  bool fp = false, afp = false;
  uint8_t mod = 0;               // Mod; r64: MVec: the lanes, of a load or store of 16 bytes or less: the bytes of one (0: 8)
  bool inv = false;              // a64: and, or, xor of the inverted b
  bool vol = false;              // MLoad: a volatile one, which is no half of a pair
  int8_t fd = NoReg, fd2 = NoReg, fa = NoReg, fb = NoReg;
  int32_t d = 0, d2 = 0, a = 0, b = 0, c = 0;   // c: a third source (MAlu's AluFma: the addend)
  Mem mem;
  int64_t imm = 0;
  RegSet clob = 0;
  int32_t call = -1;             // MFn::calls
  int32_t loc = 0;               // Fn::locs
};

struct MCallInfo {
  std::vector<std::pair<int32_t, int8_t>> uses;   // a temporary and its register
  int32_t sym = -1;
  int64_t off = 0;
  bool plt = false, variadic = false, tail = false;
  bool pop = false;              // ia32: the callee takes the address of the result off the stack
  int nfp = 0;
  uint8_t eh = EhThrough;
  struct Into { int8_t r; int32_t slot, disp; uint8_t size; };
  std::vector<Into> into;        // the registers of the result that go to a frame object right behind it
};

struct MPhiArg {
  int32_t v = 0;                 // a temporary, or 0: the constant
  Con con;
  int32_t fcon = -1;             // where the pool has it, for a float that is not zero
};
struct MPhi {
  int32_t d;
  std::vector<MPhiArg> arg;      // by the block's predecessors
};

struct MBlk {
  std::vector<MPhi> phi;
  std::vector<MIns> ins;
  int32_t loc = 0;
  uint8_t jt = Jnone, cc = 0;    // Jnz: to s1 when cc holds, else to s2
  int32_t s1 = -1, s2 = -1, jreg = 0;
  bool tail = false;
  int32_t eh = -1, pad = -1;     // as in Blk
  std::vector<int32_t> tab, pred;
  int32_t depth = 0, loop = -1;
  bool wide = false, zero = false;    // as in Blk
  bool cold = false, split = false;   // split: made for the moves of an edge
};

struct FrameObj {
  uint32_t size, align;
  int32_t off = 0;               // from the frame's base
  bool incoming = false;         // off is from the incoming arguments
  bool alloc = false;            // the IL's own, not one that the code generator needs
};

struct MFn {
  const Fn *f;
  const Machine *mc = &Mx64;
  std::vector<MBlk> blk;         // in the order of Fn::order
  std::vector<uint8_t> cls;      // of the temporaries
  std::vector<int32_t> home;     // a temporary's frame object when it has one from the start (an incoming argument), or -1
  std::vector<MCallInfo> calls;
  std::vector<FrameObj> objs;
  std::vector<std::pair<int32_t, int8_t>> params;   // the temporaries that arrive in registers
  std::vector<int32_t> layout;   // the order of the blocks in the text
  uint32_t outsize = 0;
  RegSet used = 0;
  bool hascall = false;
  bool dynamic = false;          // rsp moves (MAlloca)
  bool vector = false;           // r64: it has values in vector registers
  bool twice = false;            // it calls a function that returns twice
  int32_t vaobj = -1;            // where the registers of the variadic arguments are kept, from these on
  int vaint = 0, vafp = 0;
  bool nofp = false, guard = false;
  // tools/pathb-jit sets it for code that counts: there a value that a loop does not change is a phi of itself and of what a rare path reads
  // again, and the registers of the phis have to agree where only the last one is live across a call.
  bool webs = false;
  bool pop = false;              // MCallInfo::pop, of this function
  size_t locals = 0;             // the objects before the allocator's slots
  // Whether object a is further away from the guard word than b: the values are, then what no pointer of the program is for (a variadic
  // function's registers), and then the allocs as QBE has them, by alignment and in their order: the emitter gives the arrays last.
  bool inner(int32_t a, int32_t b) const {
    auto key = [this](int32_t k) { return (size_t)k >= locals ? 0 : objs[k].alloc ? 1 + (int)objs[k].align : 1; };
    int x = key(a), y = key(b);
    return x != y ? x < y : x && a < b;
  }
};

struct Pool {                    // float constants of the module: bits and size, and the high half of 16 bytes
  struct Num {
    int64_t first;
    int second;
    int64_t high;
    bool operator==(const Num &o) const { return first == o.first && second == o.second && high == o.high; }
  };
  struct Hash {
    size_t operator()(const Num &n) const {
      uint64_t h = (uint64_t)n.first ^ ((uint64_t)n.high * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)(uint32_t)n.second * 0x517cc1b727220a95ull);
      return (size_t)(h ^ (h >> 32));
    }
  };
  std::vector<Num> v;
  std::unordered_map<Num, int32_t, Hash> idx;
  int32_t get(int64_t bits, int size, int64_t high = 0) {
    const Num key{bits, size, high};
    if (v.size() >= 16) {
      if (idx.empty()) {
        idx.reserve(v.size() * 2);
        for (size_t i = 0; i < v.size(); i++) idx.emplace(v[i], (int32_t)i);
      }
      auto [it, inserted] = idx.emplace(key, (int32_t)v.size());
      if (!inserted) return it->second;
      v.push_back(key);
      return it->second;
    }
    for (size_t i = 0; i < v.size(); i++)
      if (v[i] == key) return (int32_t)i;
    v.push_back(key);
    return (int32_t)v.size() - 1;
  }
};

MFn select(Module &m, Fn &f, Pool &pool);     // x64-isel.cpp
void allocate(MFn &f);                        // regalloc.cpp
// refs: the symbols that the exception tables reach through DW.ref.NAME
void emit(const Module &m, MFn &f, std::string &out, int &labels, std::vector<std::string> &refs);   // emit.cpp
void emit_pool(const Pool &pool, std::string &out, const Options &opt);
void emit_ref(const std::string &name, std::string &out, const Options &opt);

}  // namespace cg
