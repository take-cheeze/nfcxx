// The last passes on a function's PTX text (--mem-opt, Fn::compile): what nvcc's code says and ptxas does not find out by itself.
//   constants   a load through the generic address of a .const variable (cvta.const) is an ld.const: a constant bank operand and not a
//               read of memory
//   reductions  an atomic whose old value nothing uses is a red
//   narrowing   a 64-bit integer of which only the low 32 bits are used (the grid's thread rank as an int) is computed in 32
//   shifts      (j + 6) >> 1, where j is a multiple of 8, is (j >> 1) + 3: the addresses of an unrolled loop's elements are at constant
//               distances from one
//   products    a 64-bit product of two widened 32-bit values is one mul.wide, and one by a power of two a shift
//   bytes       a signed byte of a word to float is one cvt from .s8 (and a shift), not two shifts and a cvt from .s32
//   vectors     the loads and stores of a float4's members, or a float2's, are one access of 16 or 8 bytes. The alignment is the
//               pointee type's, as for nvcc.
// Only registers with one definition are followed (shifts has a data-flow analysis for the others), and a line that is not understood is a use of every register in it.
#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "lower_arith.hpp"

namespace {

struct Line {
  bool code = false;               // an instruction (not a label, a comment, a brace or a declaration)
  bool guarded = false;            // @%p in front
  std::string op;                  // the opcode with its suffixes
  std::vector<std::string> args;   // its operands; [address] and {list} are one each
};

bool reg_char(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; }

// every register of a text, in order (%ctaid.x is no register: a special register's name goes on with a dot or is no %r, %rd, %f, %fd,
// %h or %p with digits)
std::vector<std::string> regs_in(const std::string &t) {
  std::vector<std::string> r;
  for (size_t k = t.find('%'); k != std::string::npos; k = t.find('%', k + 1)) {
    size_t e = k + 1;
    while (e < t.size() && reg_char(t[e])) e++;
    if (e > k + 1 && isdigit(static_cast<unsigned char>(t[e - 1]))) r.push_back(t.substr(k, e - k));
  }
  return r;
}

std::string trim(const std::string &t) {
  const size_t a = t.find_first_not_of(" \t"), b = t.find_last_not_of(" \t");
  return a == std::string::npos ? "" : t.substr(a, b - a + 1);
}

Line parse(const std::string &l) {
  Line r;
  size_t i = l.find_first_not_of(" \t");
  if (i == std::string::npos || l[i] == '/' || l[i] == '$' || l[i] == '{' || l[i] == '}' || l[i] == '.' || l[i] == '(') return r;
  if (l[i] == '@') {
    r.guarded = true;
    i = l.find(' ', i);
    if (i == std::string::npos) return r;
    i = l.find_first_not_of(' ', i);
    if (i == std::string::npos) return r;
  }
  const size_t e = l.find(';', i);
  if (e == std::string::npos || trim(l.substr(e + 1)).size()) return r;  // two instructions of an inline asm on one line
  size_t s = l.find_first_of(" \t", i);
  if (s == std::string::npos || s > e) s = e;
  r.op = l.substr(i, s - i);
  r.code = true;
  int depth = 0;
  std::string a;
  for (size_t k = s; k < e; k++) {
    const char c = l[k];
    if (c == '[' || c == '{' || c == '(') depth++;
    if (c == ']' || c == '}' || c == ')') depth--;
    if (c == ',' && depth == 0) {
      r.args.push_back(trim(a));
      a.clear();
    } else {
      a += c;
    }
  }
  if (!trim(a).empty()) r.args.push_back(trim(a));
  return r;
}

bool starts(const std::string &s, const char *p) { return s.compare(0, std::char_traits<char>::length(p), p) == 0; }
bool is_reg(const std::string &t) { return t.size() > 1 && t[0] == '%' && regs_in(t).size() == 1 && regs_in(t)[0] == t; }
bool is_int(const std::string &t) {
  size_t i = !t.empty() && t[0] == '-' ? 1 : 0;
  return i < t.size() && t.size() - i < 19 && std::all_of(t.begin() + static_cast<std::ptrdiff_t>(i), t.end(), [](char c) { return isdigit(static_cast<unsigned char>(c)); });
}

// "[BASE+OFF]" => BASE and OFF
bool address(const std::string &t, std::string &base, long long &off) {
  if (t.size() < 3 || t[0] != '[' || t.back() != ']') return false;
  const std::string b = t.substr(1, t.size() - 2);
  const size_t p = b.find_first_of("+-", 1);
  base = trim(b.substr(0, p));
  off = 0;
  if (p == std::string::npos) return true;
  std::string o = trim(b.substr(p + 1));
  if (!is_int(o)) return false;
  off = std::stoll(o) * (b[p] == '-' ? -1 : 1);
  return true;
}

// an instruction that only computes its first operand from the others
bool pure(const Line &l) {
  static const char *const OPS[] = {"mov.", "add.", "sub.", "mul.", "mad.", "cvt.", "cvta.", "shl.", "shr.", "and.", "or.", "xor.", "not.",
                                    "neg.", "abs.", "min.", "max.", "selp.", "setp.", "rem.", "div.", "popc.", "clz.", "bfe.", "bfi.",
                                    "prmt.", "fma.", "ld.param.", "ld.const."};
  if (!l.code || l.guarded || l.args.size() < 2 || !is_reg(l.args[0])) return false;
  for (const char *o : OPS)
    if (starts(l.op, o)) return true;
  return false;
}

class MemOpt {
 public:
  MemOpt(std::vector<std::string> &lines, const std::vector<std::string> &prologue, const std::map<std::string, long long> &align,
         const std::function<std::string(const std::string &)> &fresh)
      : lines_(lines), prologue_(prologue), align_(align), fresh_(fresh) {}

  void run() {
    scan();
    constants();
    reductions();
    narrow();
    scan();
    std::unordered_set<std::string> halves;
    shifts(halves, false);
    if (!halves.empty()) shifts(halves, true);
    products();
    bytes();
    vectors();
  }

 private:
  std::vector<std::string> &lines_;
  const std::vector<std::string> &prologue_;
  const std::map<std::string, long long> &align_;
  const std::function<std::string(const std::string &)> &fresh_;
  std::vector<Line> code_;                      // lines_, parsed
  std::unordered_map<std::string, int> defs_;   // register => how many lines may write it (2 for one that is not understood)
  std::unordered_map<std::string, size_t> at_;  // register with one definition in lines_ => its line

  std::unordered_map<std::string, int> values_;  // value(): register => number, and what is computed => number
  std::unordered_map<std::string, int> keys_;

  void count(const Line &l, const std::string &text, size_t k, bool body) {
    if (!l.code) {
      for (const std::string &r : regs_in(text)) defs_[r] += 2;
      return;
    }
    if (l.args.empty()) return;
    const bool none = starts(l.op, "st.") || starts(l.op, "bra") || starts(l.op, "red.") || starts(l.op, "trap") || starts(l.op, "ret") ||
                      starts(l.op, "exit") || starts(l.op, "bar.") || starts(l.op, "prefetch");
    if (none) return;
    const bool list = l.args[0][0] == '{' || l.args[0].find('|') != std::string::npos;
    if (!is_reg(l.args[0]) && !list) {
      for (const std::string &r : regs_in(text)) defs_[r] += 2;
      return;
    }
    for (const std::string &r : regs_in(l.args[0])) {
      defs_[r] += l.guarded ? 2 : 1;
      if (body && !list) at_[r] = k;
    }
  }

  void scan() {
    code_.clear();
    defs_.clear();
    at_.clear();
    values_.clear();
    keys_.clear();
    for (const std::string &l : prologue_) count(parse(l), l, 0, false);
    for (size_t k = 0; k < lines_.size(); k++) {
      code_.push_back(parse(lines_[k]));
      if (!code_[k].code) {
        const size_t i = lines_[k].find_first_not_of(" \t");
        if (i == std::string::npos || lines_[k][i] == '/' || lines_[k][i] == '$') continue;
      }
      count(code_[k], lines_[k], k, true);
    }
  }

  bool once(const std::string &r) const {
    auto d = defs_.find(r);
    return d != defs_.end() && d->second == 1;
  }

  const Line *def(const std::string &r) const {
    auto a = at_.find(r);
    return a != at_.end() && once(r) ? &code_[a->second] : nullptr;
  }

  // The register or symbol that R is a constant distance (added to OFF) from: through copies, adds of constants and cvta.to.global. STOP
  // ends the walk at a register.
  std::string root(std::string r, long long &off, const std::function<bool(const std::string &)> &stop) const {
    for (int n = 0; n < 64; n++) {
      if (stop(r)) return r;
      const Line *d = def(r);
      if (!d) return r;
      if ((starts(d->op, "mov.") || d->op == "cvta.to.global.u64") && d->args.size() == 2 && is_reg(d->args[1])) {
        r = d->args[1];
      } else if ((d->op == "add.s64" || d->op == "add.u64") && d->args.size() == 3 && is_reg(d->args[1]) && is_int(d->args[2])) {
        off += std::stoll(d->args[2]);
        r = d->args[1];
      } else {
        return r;
      }
    }
    return r;
  }

  // The number of the value that R holds: two registers whose definitions compute the same from the same values have one, so that an
  // address computed again (p[i].x, then p[i].y) is the same base. A register is a value of its own when it has several definitions, or
  // one that is no computation. The definition of a register dominates its uses, as a let's does. A register with several definitions is
  // read at a time: two reads are the same value only in the same straight code with no definition between them (value_at).
  int value_at(const std::string &r, size_t k, int depth) {
    if (once(r)) return value(r, depth);
    size_t from = k;
    while (from > 0) {
      const Line &l = code_[--from];
      if (!l.code) {
        const size_t i = lines_[from].find_first_not_of(" \t");
        if (i == std::string::npos || lines_[from][i] == '/') continue;
        break;
      }
      if (starts(l.op, "bra") || starts(l.op, "brx") || starts(l.op, "call")) break;
      if (l.args.empty() || starts(l.op, "st.")) continue;
      const std::vector<std::string> w = regs_in(l.args[0]);
      if (std::find(w.begin(), w.end(), r) != w.end()) break;
    }
    return keys_.emplace(r + "@" + std::to_string(from), static_cast<int>(keys_.size()) + 1).first->second;
  }

  int value(const std::string &r, int depth = 0) {
    auto v = values_.find(r);
    if (v != values_.end()) return v->second;
    const Line *d = depth < 200 ? def(r) : nullptr;
    int n = -1;
    if (d && pure(*d)) {
      if ((starts(d->op, "mov.") || d->op == "cvta.to.global.u64") && d->args.size() == 2 && is_reg(d->args[1])) {
        n = value_at(d->args[1], at_.at(r), depth + 1);
      } else {
        std::string key = d->op;
        for (size_t a = 1; a < d->args.size(); a++)
          key += is_reg(d->args[a]) ? "|#" + std::to_string(value_at(d->args[a], at_.at(r), depth + 1)) : "|" + d->args[a];
        n = keys_.emplace(key, static_cast<int>(keys_.size()) + 1).first->second;
      }
    }
    if (n < 0) n = keys_.emplace(r, static_cast<int>(keys_.size()) + 1).first->second;
    values_[r] = n;
    return n;
  }

  static std::string indent(const std::string &l) { return l.substr(0, l.find_first_not_of(" \t")); }

  void set(size_t k, const std::string &text) {
    lines_[k] = indent(lines_[k]) + text;
    code_[k] = parse(lines_[k]);
  }

  // each text in front of its line
  void insert(std::vector<std::pair<size_t, std::string>> &before) {
    if (before.empty()) return;
    std::vector<std::string> next;
    size_t b = 0;
    for (size_t k = 0; k < lines_.size(); k++) {
      if (b < before.size() && before[b].first == k) next.push_back(std::move(before[b++].second));
      next.push_back(std::move(lines_[k]));
    }
    lines_ = std::move(next);
    scan();
  }

  // What a 32-bit register holds: the value of ROOT plus OFF, modulo 2^32, or the number OFF. A root is a register with a single definition,
  // or what a register with several holds where paths join at a block (a loop's variable at its head), until that block is entered again.
  struct Fact {
    static constexpr int TOP = -3, NONE = -2, NUMBER = -1;
    int root = TOP;
    long long off = 0;
    bool operator==(const Fact &o) const { return root == o.root && off == o.off; }
  };

  static bool word_reg(const std::string &r) { return r.size() > 2 && r[1] == 'r' && isdigit(static_cast<unsigned char>(r[2])); }
  static bool word_copy(const std::string &op) {
    return op == "mov.u32" || op == "mov.s32" || op == "mov.b32" || op == "cvt.s32.u32" || op == "cvt.u32.s32" || op == "cvt.s32.s32" ||
           op == "cvt.u32.u32";
  }

  // How many low bits of each 32-bit register are zero, whichever of its definitions gave it its value
  std::vector<int> low_zeros(const std::unordered_map<std::string, int> &id, const std::vector<char> &unknown) const {
    std::vector<int> z(id.size(), 32);
    for (size_t i = 0; i < z.size(); i++)
      if (unknown[i]) z[i] = 0;
    auto of = [&](const std::string &t) {
      if (is_int(t)) {
        const unsigned v = static_cast<unsigned>(std::stoll(t));
        return v ? __builtin_ctz(v) : 32;
      }
      auto i = id.find(t);
      return i == id.end() ? 0 : z[static_cast<size_t>(i->second)];
    };
    for (bool more = true; more;) {
      more = false;
      for (const Line &l : code_) {
        if (!l.code || l.args.size() < 2 || !is_reg(l.args[0])) continue;
        auto d = id.find(l.args[0]);
        if (d == id.end() || starts(l.op, "st.")) continue;
        const size_t n = l.args.size();
        int v = 0;
        if (word_copy(l.op) && n == 2) v = of(l.args[1]);
        else if ((l.op == "add.s32" || l.op == "add.u32" || l.op == "sub.s32" || l.op == "sub.u32" || l.op == "or.b32") && n == 3)
          v = std::min(of(l.args[1]), of(l.args[2]));
        else if (l.op == "and.b32" && n == 3) v = std::max(of(l.args[1]), of(l.args[2]));
        else if ((l.op == "mul.lo.s32" || l.op == "mul.lo.u32") && n == 3) v = std::min(32, of(l.args[1]) + of(l.args[2]));
        else if (l.op == "shl.b32" && n == 3 && is_int(l.args[2])) v = static_cast<int>(std::min(32LL, of(l.args[1]) + std::stoll(l.args[2])));
        int &old = z[static_cast<size_t>(d->second)];
        if (v < old) {
          old = v;
          more = true;
        }
      }
    }
    return z;
  }

  // First (j + 6) >> 1 => (j >> 1) + 3, the register of j >> 1 noted in HALVES; then, as PRODUCTS, (h + 3) * 16 + p with such an h =>
  // (h * 16 + p) + 48, so that the elements of one chunk have one base
  void shifts(std::unordered_set<std::string> &halves, bool in_products) {
    std::unordered_map<std::string, int> id;
    std::vector<std::string> name;
    std::vector<char> unknown;  // written by a line that is not understood
    auto add = [&](const std::string &r, bool bad) {
      if (!word_reg(r)) return;
      auto i = id.emplace(r, static_cast<int>(name.size()));
      if (i.second) {
        name.push_back(r);
        unknown.push_back(0);
      }
      if (bad) unknown[static_cast<size_t>(i.first->second)] = 1;
    };
    bool any = false;
    for (const std::string &l : prologue_)
      for (const std::string &r : regs_in(l)) add(r, true);
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (starts(l.op, "brx")) return;  // its targets are in a table
      any = any || l.op == "shr.s32" || l.op == "shr.u32";
      const bool bad = !l.code || l.args.empty() || !is_reg(l.args[0]) || starts(l.op, "call");
      if (bad && starts(l.op, "st.")) continue;
      for (const std::string &r : regs_in(lines_[k])) add(r, bad);
    }
    if (!any) return;
    const std::vector<int> zeros = low_zeros(id, unknown);

    // the registers with several definitions have a fact at each point, the others one
    std::vector<int> slot(name.size(), -1);
    int slots = 0;
    for (size_t i = 0; i < name.size(); i++)
      if (!once(name[i])) slot[i] = slots++;

    // basic blocks
    std::vector<size_t> start{0};
    std::unordered_map<std::string, int> label;
    auto leaves = [&](const Line &l) { return l.code && (starts(l.op, "bra") || l.op == "ret" || starts(l.op, "ret.") || l.op == "exit"); };
    for (size_t k = 0; k < lines_.size(); k++) {
      const size_t i = lines_[k].find_first_not_of(" \t");
      const bool at_label = i != std::string::npos && lines_[k][i] == '$' && lines_[k].find(':') != std::string::npos;
      if ((at_label || (k > 0 && leaves(code_[k - 1]))) && start.back() != k) start.push_back(k);
      if (at_label) label[lines_[k].substr(i, lines_[k].find(':') - i)] = static_cast<int>(start.size()) - 1;
    }
    const size_t blocks = start.size();
    if (blocks * static_cast<size_t>(slots) > 40000000) return;
    start.push_back(lines_.size());
    std::vector<std::vector<int>> before(blocks);
    for (size_t b = 0; b < blocks; b++) {
      const Line &l = code_[start[b + 1] - 1];
      if (l.code && starts(l.op, "bra")) {
        auto t = l.args.empty() ? label.end() : label.find(l.args[0]);
        if (t == label.end()) return;
        before[static_cast<size_t>(t->second)].push_back(static_cast<int>(b));
      }
      if (b + 1 < blocks && !(leaves(l) && !l.guarded)) before[b + 1].push_back(static_cast<int>(b));
    }

    std::vector<Fact> single(name.size()), now;
    std::vector<char> is_root(name.size(), 0), changes(name.size(), 0);
    struct Join {
      size_t block;
      int reg;
    };
    std::vector<Join> joins;  // root number names + i
    std::map<std::pair<size_t, size_t>, int> join_of;
    const int names = static_cast<int>(name.size());
    std::vector<int> reg_of(static_cast<size_t>(slots));
    for (size_t i = 0; i < name.size(); i++)
      if (slot[i] >= 0) reg_of[static_cast<size_t>(slot[i])] = static_cast<int>(i);
    auto join = [&](size_t b, size_t i) {
      auto j = join_of.emplace(std::make_pair(b, i), names + static_cast<int>(joins.size()));
      if (j.second) joins.push_back({b, reg_of[i]});
      return Fact{j.first->second, 0};
    };
    // the register to read for a root here, "" when none has its value any more
    auto holder = [&](const Fact &f) -> std::string {
      if (f.root < names) return name[static_cast<size_t>(f.root)];
      const int reg = joins[static_cast<size_t>(f.root - names)].reg;
      return now[static_cast<size_t>(slot[static_cast<size_t>(reg)])] == Fact{f.root, 0} ? name[static_cast<size_t>(reg)] : "";
    };
    auto root_zeros = [&](const Fact &f) {
      return zeros[static_cast<size_t>(f.root < names ? f.root : joins[static_cast<size_t>(f.root - names)].reg)];
    };
    std::vector<std::vector<Fact>> out(blocks, std::vector<Fact>(static_cast<size_t>(slots)));
    bool more = false;
    auto read = [&](const std::string &t) -> Fact {
      if (is_int(t)) return {Fact::NUMBER, std::stoll(t)};
      auto i = id.find(t);
      if (i == id.end()) return {Fact::NONE, 0};
      const size_t n = static_cast<size_t>(i->second);
      if (slot[n] >= 0) return now[static_cast<size_t>(slot[n])];
      return unknown[n] ? Fact{i->second, 0} : single[n];
    };
    auto step = [&](size_t k) {
      const Line &l = code_[k];
      if (!l.code) {
        if (lines_[k].find('%') != std::string::npos)
          for (const std::string &r : regs_in(lines_[k]))
            if (auto i = id.find(r); i != id.end() && slot[static_cast<size_t>(i->second)] >= 0) now[static_cast<size_t>(slot[static_cast<size_t>(i->second)])] = {Fact::NONE, 0};
        return;
      }
      if (l.args.empty() || starts(l.op, "st.")) return;
      const bool whole = !is_reg(l.args[0]);  // a list, or a form that is not understood: whatever it names
      for (const std::string &r : regs_in(whole ? lines_[k] : l.args[0])) {
        auto i = id.find(r);
        if (i == id.end()) continue;
        const size_t n = static_cast<size_t>(i->second);
        Fact f{Fact::NONE, 0};
        if (!whole && !l.guarded) {
          if (word_copy(l.op) && l.args.size() == 2) f = read(l.args[1]);
          else if ((l.op == "add.s32" || l.op == "add.u32") && l.args.size() == 3) {
            const Fact a = read(l.args[1]), b = read(l.args[2]);
            if (a.root == Fact::TOP || b.root == Fact::TOP) f = {Fact::TOP, 0};
            else if (b.root == Fact::NUMBER && a.root != Fact::NONE) f = {a.root, a.off + b.off};
            else if (a.root == Fact::NUMBER && b.root != Fact::NONE) f = {b.root, a.off + b.off};
          }
        }
        if (f.off > 0x7fffffff || f.off < -0x7fffffffLL) f = {Fact::NONE, 0};
        if (slot[n] >= 0) {
          now[static_cast<size_t>(slot[n])] = f;
          if (f.root >= 0 && f.root < names) is_root[static_cast<size_t>(f.root)] = 1;
          continue;
        }
        if (whole) continue;  // `unknown`, its own root
        // Facts start as good as they can be and get worse until all agree; one that keeps changing is the register itself
        if (f.root == Fact::NONE || changes[n] > 6) f = {i->second, 0};
        if (single[n].root == i->second) f = single[n];
        if (f.root != Fact::TOP && !(f == single[n])) {
          single[n] = f;
          changes[n]++;
          more = true;
        }
        // a new value of a root: what the registers got from the one before is no distance from it
        if (is_root[n])
          for (Fact &o : now)
            if (o.root == i->second) o = {Fact::NONE, 0};
      }
    };
    auto enter = [&](size_t b) {
      now.assign(static_cast<size_t>(slots), Fact{b == 0 ? Fact::NONE : Fact::TOP, 0});
      if (b)
        for (const int p : before[b])
          for (size_t i = 0; i < now.size(); i++) {
            if (join_of.count({b, i})) {
              now[i] = join(b, i);
              continue;
            }
            const Fact &o = out[static_cast<size_t>(p)][i];
            if (o.root == Fact::TOP) continue;
            if (o.root >= names && joins[static_cast<size_t>(o.root - names)].block == b) now[i] = join(b, i);  // of the last time through
            else if (now[i].root == Fact::TOP) now[i] = o;
            else if (!(now[i] == o)) now[i] = join(b, i);
          }
    };
    int sweeps = 0;
    do {
      if (++sweeps > 40) return;
      more = false;
      for (size_t b = 0; b < blocks; b++) {
        enter(b);
        for (size_t k = start[b]; k < start[b + 1]; k++) step(k);
        if (now != out[b]) {
          out[b] = now;
          more = true;
        }
      }
    } while (more);

    std::vector<std::pair<size_t, std::string>> put;
    for (size_t b = 0; b < blocks; b++) {
      enter(b);
      for (size_t k = start[b]; k < start[b + 1]; k++) {
        const Line &l = code_[k];
        const bool mad = l.op == "mad.lo.s32" || l.op == "mad.lo.u32", mul = l.op == "mul.lo.s32" || l.op == "mul.lo.u32";
        if (in_products && l.code && !l.guarded && l.args.size() == (mad ? 4u : 3u) && (mad || mul) && is_reg(l.args[1])) {
          const Fact x = read(l.args[1]), c = read(l.args[2]);
          if (x.root >= 0 && x.off != 0 && c.root == Fact::NUMBER && c.off > 0 && c.off < 65536 && x.root < names && halves.count(name[static_cast<size_t>(x.root)])) {
            const std::string t = fresh_("r"), op = l.op, dest = l.args[0];
            const unsigned far = static_cast<unsigned>(x.off * c.off);
            put.emplace_back(k, indent(lines_[k]) + op + " " + t + ", " + name[static_cast<size_t>(x.root)] + ", " + std::to_string(c.off) + (mad ? ", " + l.args[3] : "") + ";");
            step(k);
            set(k, "add" + op.substr(6) + " " + dest + ", " + t + ", " + std::to_string(static_cast<int>(far)) + ";");
            continue;
          }
        }
        if (!in_products && l.code && !l.guarded && (l.op == "shr.s32" || l.op == "shr.u32") && l.args.size() == 3 && is_reg(l.args[1])) {
          const Fact x = read(l.args[1]), c = read(l.args[2]);
          if (x.root >= 0 && c.root == Fact::NUMBER && c.off > 0 && c.off < 32) {
            const int z = std::min(31, root_zeros(x));
            const std::string from = holder(x);
            // the low bits of the root are zero, so the sum carries nothing
            if (z >= c.off && x.off > 0 && x.off < (1LL << z) && !from.empty()) {
              const std::string t = fresh_("r"), op = l.op;
              put.emplace_back(k, indent(lines_[k]) + op + " " + t + ", " + from + ", " + std::to_string(c.off) + ";");
              const std::string dest = l.args[0];
              halves.insert(t);
              step(k);
              set(k, "add" + op.substr(3) + " " + dest + ", " + t + ", " + std::to_string(x.off >> c.off) + ";");
              continue;
            }
          }
        }
        step(k);
      }
    }
    insert(put);
  }

  void constants() {
    std::vector<std::pair<size_t, std::string>> before;  // line => what goes in front of it
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (!l.code || l.guarded || l.args.size() != 2 || !starts(l.op, "ld.")) continue;
      const std::string rest = l.op.substr(3);
      if (rest.find('.') != std::string::npos && !(rest[0] == 'v' && rest.find('.') == 2)) continue;  // a state space, or volatile
      std::string base;
      long long off = 0;
      if (!address(l.args[1], base, off) || !is_reg(base)) continue;
      const auto never = [](const std::string &) { return false; };
      const std::string r = root(base, off, never);
      const Line *d = def(r);
      if (d && d->op == "cvta.const.u64" && off >= 0) {
        set(k, "ld.const." + rest + " " + l.args[0] + ", [" + d->args[1] + (off ? "+" + std::to_string(off) : "") + "];");
        continue;
      }
      // an element: a sum with a register, of which one part is the variable's address
      bool in_const = false;
      for (int n = 0; d && n < 16; n++) {
        if (!((d->op == "add.s64" || d->op == "add.u64") && d->args.size() == 3 && is_reg(d->args[1]))) break;
        long long o = 0;
        const Line *b = def(root(d->args[1], o, never));
        in_const = b && b->op == "cvta.const.u64";
        if (in_const) break;
        d = b;
      }
      if (!in_const) continue;
      long long o = 0;
      address(l.args[1], base, o);
      const std::string c = fresh_("rd"), dst = l.args[0];
      before.emplace_back(k, indent(lines_[k]) + "cvta.to.const.u64 " + c + ", " + base + ";");
      set(k, "ld.const." + rest + " " + dst + ", [" + c + "+" + std::to_string(o) + "];");
    }
    insert(before);
  }

  void reductions() {
    static const char *const OPS[] = {"add", "and", "or", "xor", "min", "max", "inc", "dec"};
    auto red = [&](const Line &l) -> std::string {
      if (!l.code || l.guarded || !starts(l.op, "atom.") || l.args.size() != 3 || !is_reg(l.args[0])) return "";
      std::string o = l.op.substr(5), space;
      for (const char *s : {"global.", "shared."})
        if (starts(o, s)) {
          space = s;
          o = o.substr(space.size());
        }
      for (const char *p : OPS)
        if (o.substr(0, o.find('.')) == p) return "red." + space + o;
      return "";
    };
    bool any = false;
    for (const Line &l : code_) any = any || !red(l).empty();
    if (!any) return;
    // the registers whose values reach something other than a computation: every register of a line that is not pure (but an atomic's own
    // result), and the operands of a pure line whose result is one
    std::unordered_set<std::string> needed;
    std::unordered_map<std::string, std::vector<size_t>> made;
    std::vector<std::string> work;
    auto need = [&](const std::string &t) {
      for (const std::string &r : regs_in(t))
        if (needed.insert(r).second) work.push_back(r);
    };
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (pure(l)) {
        made[l.args[0]].push_back(k);
      } else if (!red(l).empty()) {
        need(l.args[1]);
        need(l.args[2]);
      } else {
        const size_t i = lines_[k].find_first_not_of(" \t");
        if (i != std::string::npos && lines_[k][i] != '/') need(lines_[k]);
      }
    }
    while (!work.empty()) {
      const std::string r = work.back();
      work.pop_back();
      auto m = made.find(r);
      if (m == made.end()) continue;
      for (const size_t k : m->second)
        for (size_t a = 1; a < code_[k].args.size(); a++) need(code_[k].args[a]);
    }
    for (size_t k = 0; k < lines_.size(); k++) {
      const std::string o = red(code_[k]);
      if (!o.empty() && !needed.count(code_[k].args[0])) set(k, o + " " + code_[k].args[1] + ", " + code_[k].args[2] + ";");
    }
  }

  // the 32-bit form of a 64-bit integer operation whose low half depends on its operands' low halves only, or ""
  static std::string narrow_op(const Line &l) {
    static const std::unordered_map<std::string, std::string> OPS = {
        {"add.s64", "add.s32"}, {"add.u64", "add.u32"}, {"sub.s64", "sub.s32"}, {"sub.u64", "sub.u32"}, {"mul.lo.s64", "mul.lo.s32"},
        {"mul.lo.u64", "mul.lo.u32"}, {"mad.lo.s64", "mad.lo.s32"}, {"mad.lo.u64", "mad.lo.u32"}, {"and.b64", "and.b32"},
        {"or.b64", "or.b32"}, {"xor.b64", "xor.b32"}, {"not.b64", "not.b32"}, {"neg.s64", "neg.s32"}, {"mov.u64", "mov.b32"},
        {"mov.s64", "mov.b32"}, {"mov.b64", "mov.b32"}, {"cvt.u64.u32", "mov.b32"}, {"cvt.s64.s32", "mov.b32"}, {"cvt.u64.s32", "mov.b32"},
        {"cvt.s64.u32", "mov.b32"}, {"mul.wide.s32", "mul.lo.s32"}, {"mul.wide.u32", "mul.lo.u32"}};
    if (!l.code || l.guarded || l.args.size() < 2 || !is_reg(l.args[0]) || !starts(l.args[0], "%rd")) return "";
    auto o = OPS.find(l.op);
    if (o == OPS.end()) return "";
    for (size_t a = 1; a < l.args.size(); a++)
      if (!is_reg(l.args[a]) && !is_int(l.args[a])) return "";  // a symbol's address
    return o->second;
  }

  static bool truncation(const Line &l) {
    return l.code && !l.guarded && l.args.size() == 2 && is_reg(l.args[0]) && is_reg(l.args[1]) && starts(l.args[1], "%rd") &&
           (l.op == "cvt.u32.u64" || l.op == "cvt.s32.s64" || l.op == "cvt.s32.u64" || l.op == "cvt.u32.s64");
  }

  void narrow() {
    std::unordered_set<std::string> low, out;  // the candidates, and what is none
    for (const std::string &l : prologue_)
      for (const std::string &r : regs_in(l)) out.insert(r);
    std::vector<size_t> ops;
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (!narrow_op(l).empty()) {
        low.insert(l.args[0]);
        ops.push_back(k);
      } else if (!truncation(l)) {
        for (const std::string &r : regs_in(lines_[k])) out.insert(r);
      }
    }
    for (const std::string &r : out) low.erase(r);
    for (bool again = true; again;) {
      again = false;
      for (const size_t k : ops) {
        if (low.count(code_[k].args[0])) continue;
        for (size_t a = 1; a < code_[k].args.size(); a++) again = low.erase(code_[k].args[a]) > 0 || again;
      }
    }
    if (low.empty()) return;
    std::unordered_map<std::string, std::string> name;
    std::vector<std::string> next;
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      const std::string op = narrow_op(l), in = indent(lines_[k]);
      const bool t = truncation(l) && low.count(l.args[1]);
      if (!t && (op.empty() || !low.count(l.args[0]))) {
        next.push_back(lines_[k]);
        continue;
      }
      auto half = [&](const std::string &a) -> std::string {
        if (!is_reg(a)) return std::to_string(static_cast<int>(static_cast<unsigned>(static_cast<unsigned long long>(std::stoll(a)))));
        if (low.count(a)) {
          std::string &n = name[a];
          if (n.empty()) n = fresh_("r");
          return n;
        }
        if (!starts(a, "%rd")) return a;
        const std::string c = fresh_("r");
        next.push_back(in + "cvt.u32.u64 " + c + ", " + a + ";");
        return c;
      };
      std::string args;
      for (size_t a = 1; a < l.args.size(); a++) args += ", " + half(l.args[a]);
      next.push_back(in + (t ? "mov.b32 " + l.args[0] : op + " " + half(l.args[0])) + args + ";");
    }
    lines_ = std::move(next);
  }

  // R as a 32-bit value and its extension ('s' or 'u'), when its definition is one; an integer that fits is either
  bool widened(const std::string &r, char &sign, std::string &from) const {
    std::string x = r;
    for (int n = 0; n < 16; n++) {
      const Line *d = def(x);
      if (!d || d->args.size() != 2 || !is_reg(d->args[1])) return false;
      if (d->op == "mov.u64" || d->op == "mov.s64" || d->op == "mov.b64") {
        x = d->args[1];
        continue;
      }
      if (d->op == "cvt.u64.u32" || d->op == "cvt.s64.u32") sign = 'u';
      else if (d->op == "cvt.s64.s32" || d->op == "cvt.u64.s32") sign = 's';
      else return false;
      from = d->args[1];
      return once(from);  // the 32-bit register still holds the value
    }
    return false;
  }

  void products() {
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (!l.code || l.guarded || (l.op != "mul.lo.s64" && l.op != "mul.lo.u64") || l.args.size() != 3 || !is_reg(l.args[1])) continue;
      char s1 = 0, s2 = 0;
      std::string a, b;
      const bool w = widened(l.args[1], s1, a);
      if (is_int(l.args[2])) {
        const long long c = std::stoll(l.args[2]);
        if (w && c >= 0 && c <= 0x7fffffff) set(k, std::string("mul.wide.") + s1 + "32 " + l.args[0] + ", " + a + ", " + l.args[2] + ";");
        else if (c > 0 && (c & (c - 1)) == 0) set(k, "shl.b64 " + l.args[0] + ", " + l.args[1] + ", " + std::to_string(__builtin_ctzll(static_cast<unsigned long long>(c))) + ";");
      } else if (w && is_reg(l.args[2]) && widened(l.args[2], s2, b) && s1 == s2) {
        set(k, std::string("mul.wide.") + s1 + "32 " + l.args[0] + ", " + a + ", " + b + ";");
      }
    }
  }

  // The line before K, in the same straight code, that gives R its value there; false when a label or a branch comes first
  bool defined_at(const std::string &r, size_t k, size_t &d) const {
    for (size_t n = 0; k > 0 && n < 400; n++) {
      const Line &l = code_[--k];
      if (!l.code) {
        const size_t i = lines_[k].find_first_not_of(" \t");
        if (i == std::string::npos || lines_[k][i] == '/') continue;
        return false;
      }
      if (starts(l.op, "bra") || starts(l.op, "brx") || starts(l.op, "call")) return false;
      if (l.args.empty() || starts(l.op, "st.")) continue;
      const std::vector<std::string> w = regs_in(l.args[0]);
      if (std::find(w.begin(), w.end(), r) == w.end()) continue;
      d = k;
      return !l.guarded && is_reg(l.args[0]);
    }
    return false;
  }

  bool constant(const std::string &t, size_t k, long long &v) const {
    if (is_int(t)) return v = std::stoll(t), true;
    size_t d = 0;
    return is_reg(t) && defined_at(t, k, d) && starts(code_[d].op, "mov.") && code_[d].args.size() == 2 && constant(code_[d].args[1], d, v);
  }

  // R at line K is a field of WIDTH bits, from bit SHIFT, of register X (as it is at line AT), sign-extended (SGN) or not. A word of 32 bits
  // is itself.
  struct Field {
    std::string x;
    size_t at = 0;
    long long shift = 0, width = 32;
    bool sgn = false;
  };
  Field field(const std::string &r, size_t k, int depth) const {
    const Field self{r, k, 0, 32, false};
    size_t d = 0;
    if (depth > 12 || !starts(r, "%r") || starts(r, "%rd") || !defined_at(r, k, d)) return self;
    const Line &l = code_[d];
    if (l.args.size() < 2 || !is_reg(l.args[1]) || !starts(l.args[1], "%r") || starts(l.args[1], "%rd")) return self;
    if (l.op == "mov.u32" || l.op == "mov.s32" || l.op == "mov.b32" || l.op == "cvt.s32.u32" || l.op == "cvt.u32.s32" || l.op == "cvt.s32.s32" ||
        l.op == "cvt.u32.u32")
      return field(l.args[1], d, depth + 1);
    long long c = 0, w = 0;
    if (l.args.size() == 4 && l.op == "bfe.s32" && constant(l.args[2], d, c) && constant(l.args[3], d, w) && c >= 0 && w > 0 && c + w <= 32) {
      Field f = field(l.args[1], d, depth + 1);
      if (c + w > f.width) return self;
      return {f.x, f.at, f.shift + c, w, true};
    }
    if (l.args.size() != 3 || !constant(l.args[2], d, c) || c < 0) return self;
    if (l.op == "and.b32" && c > 0 && c < 0x7fffffff && ((c + 1) & c) == 0) {
      Field f = field(l.args[1], d, depth + 1);
      w = __builtin_popcountll(static_cast<unsigned long long>(c));
      if (w > f.width) return self;
      return {f.x, f.at, f.shift, w, false};
    }
    if (c < 32 && (l.op == "shr.u32" || l.op == "shr.s32")) {
      // the low bits of a shifted value: a signed shift's copies of the sign are not a part of the word
      size_t e = 0;
      if (l.op == "shr.s32" && defined_at(l.args[1], d, e) && code_[e].op == "shl.b32" && code_[e].args.size() == 3 && is_reg(code_[e].args[1]) &&
          constant(code_[e].args[2], e, w) && w == c) {
        Field f = field(code_[e].args[1], e, depth + 1);
        if (32 - c <= f.width) return {f.x, f.at, f.shift, 32 - c, true};
        return self;
      }
      Field f = field(l.args[1], d, depth + 1);
      if (f.width <= c || f.width != 32 || f.sgn) return self;
      return {f.x, f.at, f.shift + c, 32 - c, l.op == "shr.s32"};
    }
    return self;
  }

  void bytes() {
    std::vector<std::pair<size_t, std::string>> before;
    for (size_t k = 0; k < lines_.size(); k++) {
      const Line &l = code_[k];
      if (!l.code || l.guarded || l.op != "cvt.rn.f32.s32" || l.args.size() != 2 || !is_reg(l.args[1])) continue;
      const Field f = field(l.args[1], k, 0);
      if (f.width != 8 || !f.sgn || f.shift > 24) continue;
      // the word still has its value here
      size_t a = 0, b = 0;
      const bool da = defined_at(f.x, f.at, a), db = defined_at(f.x, k, b);
      if (!once(f.x) && !(da && db && a == b)) continue;
      std::string src = f.x;
      if (f.shift) {
        src = fresh_("r");
        before.emplace_back(k, indent(lines_[k]) + "shr.u32 " + src + ", " + f.x + ", " + std::to_string(f.shift) + ";");
      }
      set(k, "cvt.rn.f32.s8 " + l.args[0] + ", " + src + ";");
    }
    insert(before);
  }

  struct Access {
    size_t line;
    long long off;
    int size;
    std::string reg, base;
  };

  // ld.global or st.global of one 4- or 8-byte value: its base, a register whose pointee type is aligned to 8 or 16 bytes
  bool access(size_t k, bool &store, std::string &op, Access &a) {
    const Line &l = code_[k];
    if (!l.code || l.guarded || l.args.size() != 2) return false;
    store = starts(l.op, "st.global.");
    if (!store && !starts(l.op, "ld.global.")) return false;
    op = store ? "st.global" : starts(l.op, "ld.global.nc.") ? "ld.global.nc" : "ld.global";
    const std::string ty = l.op.substr(op.size() + 1);
    if (ty != "f32" && ty != "b32" && ty != "s32" && ty != "u32" && ty != "f64" && ty != "b64" && ty != "s64" && ty != "u64") return false;
    a.size = ty[1] == '3' ? 4 : 8;
    a.reg = l.args[store ? 1 : 0];
    std::string r;
    a.off = 0;
    if (!is_reg(a.reg) || !once(a.reg) || !address(l.args[store ? 0 : 1], r, a.off) || !is_reg(r)) return false;
    a.base = root(r, a.off, [&](const std::string &x) {
      auto f = align_.find(x);
      return f != align_.end() && f->second >= 8;
    });
    auto f = align_.find(a.base);
    if (f == align_.end() || f->second < 8 || !once(a.base)) return false;
    a.line = k;
    return true;
  }

  std::map<size_t, std::vector<std::string>> put_;  // line => what stands in its place
  std::vector<Access> group_;
  std::string group_op_;
  int group_base_ = 0;  // the value() of its bases

  void flush() {
    std::vector<Access> g;
    g.swap(group_);
    if (g.size() < 2) return;
    const bool store = group_op_[0] == 's';
    long long align = 0;
    for (const Access &a : g) align = std::max(align, align_.at(a.base));
    std::unordered_set<size_t> used;
    for (const int bytes : {16, 8}) {
      if (align % bytes) continue;
      for (const Access &first : g) {
        const int size = first.size, n = bytes / size;
        if (((first.off % bytes) + bytes) % bytes >= (store || bytes == 8 ? 1 : 2 * size) || n < 2) continue;
        const long long start = first.off - ((first.off % bytes) + bytes) % bytes;
        std::vector<const Access *> part(static_cast<size_t>(n), nullptr);
        size_t have = 0;
        for (const Access &x : g)
          if (x.size == size && !used.count(x.line) && x.off >= start && x.off < start + bytes && (x.off - start) % size == 0) {
            const Access *&p = part[static_cast<size_t>((x.off - start) / size)];
            if (!p) have++;
            p = &x;
          }
        // three members of a float4 are read with the fourth; every byte written must be
        if (have < static_cast<size_t>(n) && (store || n != 4 || have < 3)) continue;
        std::string list;
        size_t at = store ? 0 : lines_.size();
        for (const Access *p : part) {
          list += (list.empty() ? "" : ", ") + (p ? p->reg : fresh_(size == 4 ? "r" : "rd"));
          if (p) at = store ? std::max(at, p->line) : std::min(at, p->line);
        }
        for (const Access *p : part)
          if (p) {
            used.insert(p->line);
            put_[p->line];
          }
        std::string base;
        for (const Access *p : part)
          if (p && p->line == at) base = p->base;
        const std::string b = fresh_("rd"), in = indent(lines_[at]), where = "[" + b + "+" + std::to_string(start) + "]";
        const std::string op = group_op_ + ".v" + std::to_string(n) + (size == 4 ? ".b32 " : ".b64 ");
        put_[at] = {in + "cvta.to.global.u64 " + b + ", " + base + ";",
                    in + op + (store ? where + ", {" + list + "};" : "{" + list + "}, " + where + ";")};
      }
    }
  }

  // Accesses of one object in straight code: a store moves down to the group's last one, a load up to its first, over computations only
  void vectors() {
    put_.clear();
    std::unordered_map<std::string, size_t> seen;  // register => the last line that names it
    for (size_t k = 0; k < lines_.size(); k++) {
      bool store = false;
      std::string op;
      Access a{};
      const Line &l = code_[k];
      if (access(k, store, op, a)) {
        const int base = value(a.base);
        bool same = !group_.empty() && op == group_op_ && base == group_base_;
        for (const Access &x : group_) same = same && (a.off + a.size <= x.off || x.off + x.size <= a.off);
        if (same && !store) {
          // the value may not be named between the first load and this one
          auto s = seen.find(a.reg);
          same = s == seen.end() || s->second < group_.front().line;
        }
        if (!same) flush();
        group_base_ = base;
        group_op_ = op;
        group_.push_back(a);
      } else if (l.code && !pure(l)) {
        flush();
      } else if (!l.code) {
        const size_t i = lines_[k].find_first_not_of(" \t");
        if (i != std::string::npos && lines_[k][i] != '/') flush();
      }
      for (const std::string &r : regs_in(lines_[k])) seen[r] = k;
    }
    flush();
    if (put_.empty()) return;
    std::vector<std::string> next;
    for (size_t k = 0; k < lines_.size(); k++) {
      auto p = put_.find(k);
      if (p == put_.end()) next.push_back(std::move(lines_[k]));
      else next.insert(next.end(), p->second.begin(), p->second.end());
    }
    lines_ = std::move(next);
  }
};

}  // namespace

void mem_opt(std::vector<std::string> &lines, const std::vector<std::string> &prologue, const std::map<std::string, long long> &align,
             const std::function<std::string(const std::string &)> &fresh) {
  MemOpt(lines, prologue, align, fresh).run();
}
