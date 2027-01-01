// RegFacts: the facts of one program point, register -> kind (type_facts and what reads it), and PcIndex: the index of the
// instruction at a pc. Included by mrb_lower.cpp at the start of its unnamed namespace.
//
// RegFacts stands where a std::map<std::uint32_t, int> stood, with the members of it the lowering uses and the same order
// (by register), equality and comparison, so what is computed from it is the same. It is one sorted array: a copy is one
// allocation and one block copy instead of a tree node per register, and two of them compare as arrays. The data flow of
// type_facts copies and compares the facts of every instruction on every visit, and a versioning trial (ver_version) runs it
// on the whole body again: the tree nodes were most of its time.
//
// Unlike a map's, its iterators and references end at the next insertion or removal. operator[] therefore gives no int& but
// a Ref, which can only be assigned or read in the expression that made it (its members want an rvalue), and reads by the
// register, not by a place in the array: `f[a] = f[b]` is safe. MRBBC_REGFACTS_PARANOID (a test build's) moves the array at
// every insertion and removal, so that an address sanitizer sees an iterator kept across one.

// One register's fact, with a pair's member names, order and equality. It is a trivial type, which a std::pair is not (its
// assignment is its own): a copy of the array is one block copy, not a loop over the registers.
struct RegFact {
  std::uint32_t first;
  int second;
  RegFact() = default;
  RegFact(std::uint32_t k, int v) : first(k), second(v) {}
  operator std::pair<std::uint32_t, int>() const { return {first, second}; }
  friend bool operator==(const RegFact &a, const RegFact &b) { return a.first == b.first && a.second == b.second; }
  friend bool operator!=(const RegFact &a, const RegFact &b) { return !(a == b); }
  friend bool operator<(const RegFact &a, const RegFact &b) { return a.first < b.first || (a.first == b.first && a.second < b.second); }
};
static_assert(std::is_trivial<RegFact>::value, "RegFact is copied as a block");

class RegFacts {
 public:
  using key_type = std::uint32_t;
  using mapped_type = int;
  using value_type = RegFact;
  using Vec = std::vector<value_type>;
  using iterator = Vec::iterator;
  using const_iterator = Vec::const_iterator;
  using reverse_iterator = Vec::reverse_iterator;
  using const_reverse_iterator = Vec::const_reverse_iterator;
  using size_type = std::size_t;

  class Ref {
   public:
    Ref(RegFacts *m, std::uint32_t k) : m_(m), k_(k) {}
    Ref(const Ref &) = delete;
    operator int() const && { return m_->slot(k_); }
    int operator=(int v) && { return m_->slot(k_) = v; }
    int operator=(const Ref &o) && {
      const int v = o.m_->slot(o.k_);
      return m_->slot(k_) = v;
    }
    int operator|=(int v) && { return m_->slot(k_) |= v; }
    int operator&=(int v) && { return m_->slot(k_) &= v; }
    int operator+=(int v) && { return m_->slot(k_) += v; }

   private:
    RegFacts *m_;
    std::uint32_t k_;
  };

  RegFacts() = default;
  RegFacts(std::initializer_list<value_type> init) {
    for (const value_type &e : init) insert(e);
  }

  iterator begin() { return v_.begin(); }
  iterator end() { return v_.end(); }
  const_iterator begin() const { return v_.begin(); }
  const_iterator end() const { return v_.end(); }
  const_iterator cbegin() const { return v_.begin(); }
  const_iterator cend() const { return v_.end(); }
  reverse_iterator rbegin() { return v_.rbegin(); }
  reverse_iterator rend() { return v_.rend(); }
  const_reverse_iterator rbegin() const { return v_.rbegin(); }
  const_reverse_iterator rend() const { return v_.rend(); }
  bool empty() const { return v_.empty(); }
  size_type size() const { return v_.size(); }
  void clear() { v_.clear(); }
  void reserve(size_type n) { v_.reserve(n); }  // (not a map's: room for n registers)
  void swap(RegFacts &o) { v_.swap(o.v_); }

  iterator lower_bound(std::uint32_t k) { return v_.begin() + static_cast<std::ptrdiff_t>(pos(k)); }
  const_iterator lower_bound(std::uint32_t k) const { return v_.begin() + static_cast<std::ptrdiff_t>(pos(k)); }
  iterator find(std::uint32_t k) {
    const std::size_t p = pos(k);
    return p < v_.size() && v_[p].first == k ? v_.begin() + static_cast<std::ptrdiff_t>(p) : v_.end();
  }
  const_iterator find(std::uint32_t k) const {
    const std::size_t p = pos(k);
    return p < v_.size() && v_[p].first == k ? v_.begin() + static_cast<std::ptrdiff_t>(p) : v_.end();
  }
  size_type count(std::uint32_t k) const {
    const std::size_t p = pos(k);
    return p < v_.size() && v_[p].first == k ? 1 : 0;
  }
  int at(std::uint32_t k) const {
    const std::size_t p = pos(k);
    if (p == v_.size() || v_[p].first != k) throw std::out_of_range("RegFacts::at");
    return v_[p].second;
  }
  // (as a map's: the register is there afterwards, with 0 when it was not)
  Ref operator[](std::uint32_t k) {
    slot(k);
    return Ref(this, k);
  }

  std::pair<iterator, bool> emplace(std::uint32_t k, int v) {
    const std::size_t p = pos(k);
    if (p < v_.size() && v_[p].first == k) return {v_.begin() + static_cast<std::ptrdiff_t>(p), false};
    put(p, k, v);
    return {v_.begin() + static_cast<std::ptrdiff_t>(p), true};
  }
  std::pair<iterator, bool> insert(const value_type &e) { return emplace(e.first, e.second); }
  template <class It>
  void insert(It first, It last) {
    for (; first != last; ++first) emplace(first->first, first->second);
  }
  size_type erase(std::uint32_t k) {
    const std::size_t p = pos(k);
    if (p == v_.size() || v_[p].first != k) return 0;
    cut(p, p + 1);
    return 1;
  }
  iterator erase(const_iterator it) {
    const std::size_t p = static_cast<std::size_t>(it - v_.cbegin());
    cut(p, p + 1);
    return v_.begin() + static_cast<std::ptrdiff_t>(p);
  }
  iterator erase(const_iterator first, const_iterator last) {
    const std::size_t p = static_cast<std::size_t>(first - v_.cbegin()), q = static_cast<std::size_t>(last - v_.cbegin());
    cut(p, q);
    return v_.begin() + static_cast<std::ptrdiff_t>(p);
  }

  friend bool operator==(const RegFacts &a, const RegFacts &b) { return a.v_ == b.v_; }
  friend bool operator!=(const RegFacts &a, const RegFacts &b) { return a.v_ != b.v_; }
  friend bool operator<(const RegFacts &a, const RegFacts &b) { return a.v_ < b.v_; }

 private:
  // the first place whose register is not below k
  std::size_t pos(std::uint32_t k) const {
    std::size_t lo = 0, hi = v_.size();
    // (a new register is most often past the last one)
    if (hi != 0 && v_[hi - 1].first < k) return hi;
    while (lo < hi) {
      const std::size_t mid = (lo + hi) / 2;
      if (v_[mid].first < k) lo = mid + 1;
      else hi = mid;
    }
    return lo;
  }
  int &slot(std::uint32_t k) {
    const std::size_t p = pos(k);
    if (p == v_.size() || v_[p].first != k) put(p, k, 0);
    return v_[p].second;
  }
  void put(std::size_t p, std::uint32_t k, int v) {
#ifdef MRBBC_REGFACTS_PARANOID
    Vec moved;
    moved.reserve(v_.size() + 1);
    moved.assign(v_.begin(), v_.end());
    v_.swap(moved);
#endif
    v_.insert(v_.begin() + static_cast<std::ptrdiff_t>(p), value_type(k, v));
  }
  void cut(std::size_t p, std::size_t q) {
    v_.erase(v_.begin() + static_cast<std::ptrdiff_t>(p), v_.begin() + static_cast<std::ptrdiff_t>(q));
#ifdef MRBBC_REGFACTS_PARANOID
    Vec moved(v_.begin(), v_.end());
    v_.swap(moved);
#endif
  }

  Vec v_;
};

// The index of the instruction at a pc, where a std::map<std::size_t, std::size_t> filled by `at[insns[i].pc] = i` stood: an
// array by pc (a body's pcs are small numbers), so a lookup is one load.
class PcIndex {
 public:
  static constexpr std::size_t npos = static_cast<std::size_t>(-1);
  explicit PcIndex(const std::vector<mrb::Insn> &insns) {
    std::size_t top = 0;
    if (!insns.empty()) base_ = insns[0].pc;
    for (const mrb::Insn &in : insns) {
      top = std::max<std::size_t>(top, in.pc);
      base_ = std::min<std::size_t>(base_, in.pc);
    }
    if (!insns.empty()) at_.assign(top - base_ + 1, kNone);
    for (std::size_t i = 0; i < insns.size(); ++i) at_[insns[i].pc - base_] = static_cast<std::uint32_t>(i);
  }
  // the index, or npos when no instruction starts at pc
  std::size_t find(std::size_t pc) const {
    return pc >= base_ && pc - base_ < at_.size() && at_[pc - base_] != kNone ? at_[pc - base_] : npos;
  }

 private:
  static constexpr std::uint32_t kNone = 0xffffffffu;
  std::size_t base_ = 0;  // the lowest pc (a part of a body starts above 0)
  std::vector<std::uint32_t> at_;
};
