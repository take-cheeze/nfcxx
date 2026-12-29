// mruby RITE binary reader (format 04.00, the RITE0400 files that mrbc 4.0.0 writes). See docs/notes/mrbbc-pathb.md.
//
// read_module() parses the binary header, the IREP section (the irep tree with its pools, symbols, catch tables and
// iseq bytes), and the optional DBG and LVAR sections, and checks that the file ends exactly after the END footer.
// decode_iseq() splits an irep's iseq into instructions (opcode, EXT prefix, operands). Layouts follow mruby's
// src/dump.c (writer) and src/load.c (reader); the operand widths follow include/mruby/ops.h (FETCH_*_n macros).
// Multi-byte integers are big-endian, except the bits of a float constant (little-endian, as dump.c writes them).
#ifndef NFCXX_MRB_RITE_HPP
#define NFCXX_MRB_RITE_HPP

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

namespace mrb {

// Opcode numbers, from the generated table mrb_opcodes.inc (ops.h order).
enum Opcode {
#define OPCODE(name, fmt) OP_##name,
#include "mrb_opcodes.inc"
#undef OPCODE
  NUM_OPCODES
};

// The mnemonic of an opcode number, or "?" when it is out of range.
const char *op_name(int op);

struct ReadError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A constant of the pool (dump.c's write_pool_block). Strings keep their bytes, big integers their raw record.
struct Pool {
  enum class Kind { Int, Float, Str, BigInt };
  Kind kind = Kind::Int;
  std::int64_t i = 0;  // Int
  double f = 0.0;      // Float
  std::string s;       // Str: the bytes; BigInt: the record (length byte, sign byte, magnitude)
};

// One catch handler: type 0 (rescue) or 1 (ensure), the iseq range [begin, end) and the jump target (byte offsets).
struct Catch {
  std::uint8_t type = 0;
  std::uint32_t begin = 0, end = 0, target = 0;
};

// One irep: the header counts, the iseq bytes, the catch table, the pool, the symbols (sym_null marks a null symbol,
// which dump.c writes as length 0xFFFF), the local variable names when an LVAR section gives them (lv[i] names register
// i + 1; "" when the file has none), and the child ireps.
struct DbgFile {
  std::uint32_t start_pos = 0;
  std::uint16_t name_idx = 0;
  std::uint8_t type = 0;              // 2: a packed map (mrbc's); 0 and 1 carry no lines here
  std::vector<std::uint8_t> packed;   // the packed map's bytes: (pc delta, line delta) varint pairs
};


struct Irep;

// The child ireps of an irep: a run of Module::ireps, which owns them (the reader lays it out). It has the read-only
// part of a std::vector's interface; copying it copies the view, not the ireps.
class IrepList {
 public:
  IrepList() = default;
  IrepList(Irep *first, std::size_t count) : first_(first), count_(count) {}
  std::size_t size() const { return count_; }
  bool empty() const { return count_ == 0; }
  inline Irep *begin();
  inline Irep *end();
  inline const Irep *begin() const;
  inline const Irep *end() const;
  inline Irep &operator[](std::size_t i);
  inline const Irep &operator[](std::size_t i) const;
  inline Irep &at(std::size_t i);  // (throws std::out_of_range, as a vector's)
  inline const Irep &at(std::size_t i) const;

 private:
  Irep *first_ = nullptr;
  std::size_t count_ = 0;
};

struct Irep {
  std::uint16_t nlocals = 0, nregs = 0;
  std::vector<std::uint8_t> iseq;  // ilen bytes
  std::vector<Catch> catches;
  std::vector<Pool> pool;
  std::vector<std::string> syms;
  std::vector<bool> sym_null;
  std::vector<std::string> lv;
  bool has_lv = false;
  bool has_dbg = false;
  std::vector<DbgFile> dbg_files;
  IrepList reps;
  // (an irep is one element of its module's array: a copy would be outside it, with the same children)
  Irep() = default;
  Irep(Irep &&) = default;
  Irep &operator=(Irep &&) = default;
  Irep(const Irep &) = delete;
  Irep &operator=(const Irep &) = delete;
};

inline Irep *IrepList::begin() { return first_; }
inline Irep *IrepList::end() { return first_ + count_; }
inline const Irep *IrepList::begin() const { return first_; }
inline const Irep *IrepList::end() const { return first_ + count_; }
inline Irep &IrepList::operator[](std::size_t i) { return first_[i]; }
inline const Irep &IrepList::operator[](std::size_t i) const { return first_[i]; }
inline Irep &IrepList::at(std::size_t i) {
  if (i >= count_) throw std::out_of_range("irep child " + std::to_string(i) + " of " + std::to_string(count_));
  return first_[i];
}
inline const Irep &IrepList::at(std::size_t i) const {
  if (i >= count_) throw std::out_of_range("irep child " + std::to_string(i) + " of " + std::to_string(count_));
  return first_[i];
}

// A RITE file. Every irep of it is an element of `ireps`, one array, in the order of the file's records (the irep tree
// in preorder: the root, then each irep's children as one run before the runs of the ireps below them). So the address
// order of two ireps is a property of the program, not of the allocator: the containers the lowering keys by an irep's
// address (std::map<const Irep *, ...>, of which it has many) iterate in the same order in every build and run, and
// what they feed into the output is the same. The array is not resized after reading (the ireps' `reps` point into
// it), so a Module moves but does not copy.
struct Module {
  std::uint32_t binary_size = 0;
  std::string compiler;          // "MATZ"
  std::string compiler_version;  // "0000"
  std::vector<std::string> dbg_filenames;
  std::vector<Irep> ireps;       // every irep; the top-level one (the main program, irep 0) first
  Irep &root() { return ireps.front(); }
  const Irep &root() const { return ireps.front(); }
  Module() = default;
  Module(Module &&) = default;
  Module &operator=(Module &&) = default;
  Module(const Module &) = delete;
  Module &operator=(const Module &) = delete;
};

// The line of the instruction at pc (debug.c's debug_get_line of the file the pc is in), and that file's index in the
// module's file table; -1 without debug information.
int dbg_line(const Irep &irep, std::size_t pc, std::uint16_t *name_idx);

// Reads a whole RITE file. Throws ReadError with the reason (a message that names the offset) for anything malformed.
Module read_module(const std::uint8_t *data, std::size_t size);

// A short list of plain values (an instruction's operands, the registers it reads) with room for N of them in the object
// itself, where a std::vector stood: such a list is made and copied for every instruction, and a vector allocates for each.
// It has the members of std::vector that the tools use; at() throws what vector's throws, with the same message.
template <class T, std::size_t N>
class SmallVec {
 public:
  using value_type = T;
  using iterator = T *;
  using const_iterator = const T *;
  SmallVec() = default;
  SmallVec(std::initializer_list<T> l) {
    for (const T &v : l) push_back(v);
  }
  SmallVec(const SmallVec &o) { copy_from(o); }
  SmallVec(SmallVec &&o) noexcept { take_from(o); }
  SmallVec &operator=(const SmallVec &o) {
    if (this != &o) {
      n_ = 0;
      copy_from(o);
    }
    return *this;
  }
  SmallVec &operator=(SmallVec &&o) noexcept {
    if (this != &o) {
      delete[] heap_;
      take_from(o);
    }
    return *this;
  }
  ~SmallVec() { delete[] heap_; }

  std::size_t size() const { return n_; }
  bool empty() const { return n_ == 0; }
  T *data() { return heap_ != nullptr ? heap_ : in_; }
  const T *data() const { return heap_ != nullptr ? heap_ : in_; }
  T *begin() { return data(); }
  T *end() { return data() + n_; }
  const T *begin() const { return data(); }
  const T *end() const { return data() + n_; }
  T &operator[](std::size_t i) { return data()[i]; }
  const T &operator[](std::size_t i) const { return data()[i]; }
  T &at(std::size_t i) {
    range_check(i);
    return data()[i];
  }
  const T &at(std::size_t i) const {
    range_check(i);
    return data()[i];
  }
  T &front() { return data()[0]; }
  const T &front() const { return data()[0]; }
  T &back() { return data()[n_ - 1]; }
  const T &back() const { return data()[n_ - 1]; }
  void clear() { n_ = 0; }
  void push_back(const T &v) {
    const T kept = v;  // (v may be an element of this list)
    if (n_ == cap_) grow(cap_ * 2);
    data()[n_++] = kept;
  }
  // (as vector's erase of a range: what follows it moves down)
  T *erase(const T *first, const T *last) {
    T *const to = data() + (first - data());
    const std::size_t tail = static_cast<std::size_t>(end() - last);
    if (first != last && tail != 0) std::memmove(to, last, tail * sizeof(T));
    n_ -= static_cast<std::size_t>(last - first);
    return to;
  }
  friend bool operator==(const SmallVec &a, const SmallVec &b) {
    if (a.n_ != b.n_) return false;
    for (std::size_t i = 0; i < a.n_; ++i) {
      if (!(a.data()[i] == b.data()[i])) return false;
    }
    return true;
  }
  friend bool operator!=(const SmallVec &a, const SmallVec &b) { return !(a == b); }

 private:
  void range_check(std::size_t i) const {
    if (i < n_) return;
    char msg[128];
    std::snprintf(msg, sizeof msg, "vector::_M_range_check: __n (which is %zu) >= this->size() (which is %zu)", i, n_);
    throw std::out_of_range(msg);
  }
  void grow(std::size_t cap) {
    T *const to = new T[cap];
    std::memcpy(to, data(), n_ * sizeof(T));
    delete[] heap_;
    heap_ = to;
    cap_ = cap;
  }
  void copy_from(const SmallVec &o) {
    if (o.n_ > cap_) grow(o.n_);
    std::memcpy(data(), o.data(), o.n_ * sizeof(T));
    n_ = o.n_;
  }
  // (heap_ is this list's no longer, or was never: o's elements and its allocation become this list's)
  void take_from(SmallVec &o) noexcept {
    heap_ = o.heap_;
    cap_ = o.cap_;
    n_ = o.n_;
    if (heap_ == nullptr) std::memcpy(in_, o.in_, n_ * sizeof(T));
    o.heap_ = nullptr;
    o.cap_ = N;
    o.n_ = 0;
  }

  T *heap_ = nullptr;  // the elements once there are more than N
  std::size_t n_ = 0, cap_ = N;
  T in_[N];
};

// One instruction. An EXT1..EXT3 prefix is an instruction of its own (name "EXT1", no operands); the instruction it
// widens follows it with ext set to 1..3, and its operands are as wide as the FETCH_*_n macro of that opcode.
struct Insn {
  std::size_t pc = 0;   // byte offset of the first byte in the iseq
  std::size_t len = 0;  // bytes
  int op = 0;           // opcode number
  int ext = 0;          // 0 unless this instruction is widened by a prefix
  std::string name;     // mnemonic
  SmallVec<std::uint32_t, 3> args;  // operands in order, unsigned as read; the signed ones are reinterpreted by the op
  bool kernel = false;  // a send to the Kernel constant made a self call (decode_lowered)
};

// The instructions of an irep's iseq, in order. Throws ReadError for an unknown opcode, an EXT prefix that is not
// followed by a widened instruction, or an instruction that runs past the end.
std::vector<Insn> decode_iseq(const Irep &irep);

// The operand widths (in bits) of an opcode's format under an EXT prefix (0 for none): exposed for the tests.
std::vector<int> operand_widths(int op, int ext);

}  // namespace mrb

#endif  // NFCXX_MRB_RITE_HPP
