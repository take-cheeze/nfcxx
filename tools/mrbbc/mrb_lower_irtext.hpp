// IrText: the text the lowering writes (a body's IR, the data items, a function's parts), where a std::ostringstream stood.
// Included by mrb_lower.cpp at the start of its unnamed namespace.
//
// It is a std::string with the members of the stream that the lowering uses, and writes the same bytes: text as it is, a
// char as itself, an integer in decimal (the "C" locale's, with no grouping). An insert is an append to the string, where
// the stream's went through a sentry, the buffer's virtual xsputn and, for a number, the locale's num_put. Only the types
// below can be inserted: any other (a bool, a double, an unsigned short, an enum, a pointer) does not compile, instead of being
// written some other way than the stream wrote it.
//
// As an output string stream's, the put position is 0 after str(TEXT) (a write there replaces the text's start) until
// seekp(0, std::ios::end), and tellp() is that position.

class IrText {
 public:
  IrText() = default;

  IrText &operator<<(const char *s) { return put(s, std::strlen(s)); }
  IrText &operator<<(const std::string &s) { return put(s.data(), s.size()); }
  IrText &operator<<(std::string_view s) { return put(s.data(), s.size()); }
  IrText &operator<<(char ch) { return put(&ch, 1); }
  IrText &operator<<(short v) { return number(v); }
  IrText &operator<<(int v) { return number(v); }
  IrText &operator<<(unsigned v) { return number(v); }
  IrText &operator<<(long v) { return number(v); }
  IrText &operator<<(unsigned long v) { return number(v); }
  IrText &operator<<(long long v) { return number(v); }
  IrText &operator<<(unsigned long long v) { return number(v); }
  template <class T>
  IrText &operator<<(const T &) = delete;

  IrText &write(const char *s, std::streamsize n) { return put(s, static_cast<std::size_t>(n)); }

  // "  ", the text and a newline, as one append (Ctx::line)
  IrText &line(const std::string &s) {
    if (pos_ != s_.size()) return *this << "  " << s << "\n";
    const std::size_t at = s_.size();
    s_.resize(at + s.size() + 3);
    char *const to = &s_[at];
    to[0] = ' ';
    to[1] = ' ';
    std::memcpy(to + 2, s.data(), s.size());
    to[2 + s.size()] = '\n';
    pos_ = s_.size();
    return *this;
  }

  std::string str() const { return s_; }
  // the text, not copied: as str() until the next write
  const std::string &text() const { return s_; }
  std::size_t size() const { return s_.size(); }
  // room for n bytes of text (a body's, whose length is about known when it starts)
  void reserve(std::size_t n) { s_.reserve(n); }
  // The text from `from` on is taken off and returned (keep false: dropped, and "" returned), and the put position is the
  // new end: what `all = str(); str(all.substr(0, from)); seekp(0, end)` did with `all.substr(from)`, without the copies.
  std::string cut(std::size_t from, bool keep = true) {
    if (from > s_.size()) throw std::out_of_range("IrText::cut past the text");
    std::string tail = keep ? s_.substr(from) : std::string();
    s_.resize(from);
    pos_ = s_.size();
    return tail;
  }
  // the text, moved out: the IrText is empty afterwards
  std::string take() {
    std::string out = std::move(s_);
    s_.clear();
    pos_ = 0;
    return out;
  }
  void str(std::string s) {
    s_ = std::move(s);
    pos_ = 0;
  }
  std::streamoff tellp() const { return static_cast<std::streamoff>(pos_); }
  IrText &seekp(std::streamoff off, std::ios_base::seekdir dir) {
    const std::streamoff base = dir == std::ios_base::beg ? 0 : static_cast<std::streamoff>(dir == std::ios_base::cur ? pos_ : s_.size());
    if (base + off < 0 || static_cast<std::size_t>(base + off) > s_.size()) throw std::logic_error("IrText::seekp past the text");
    pos_ = static_cast<std::size_t>(base + off);
    return *this;
  }

 private:
  IrText &put(const char *s, std::size_t n) {
    if (pos_ == s_.size()) s_.append(s, n);
    else s_.replace(pos_, std::min(n, s_.size() - pos_), s, n);
    pos_ += n;
    return *this;
  }
  template <class T>
  IrText &number(T v) {
    char digits[24];
    const auto end = std::to_chars(digits, digits + sizeof digits, v);
    return put(digits, static_cast<std::size_t>(end.ptr - digits));
  }

  std::string s_;
  std::size_t pos_ = 0;
};

// The start of a text built by a chain of + (`"(let " + name + " " + type + ...`, the lowering's idiom for a line of IR):
// the string the first + makes has room for the rest of a line, so the appends that follow do not allocate again, where
// the standard operator's result has room for its two operands alone and grows two or three times over a line. The
// text is the same. (These are better matches than the standard templates when no operand is a temporary string; a
// chain that starts with one goes on as before.)
inline std::string cat_start(const char *a, std::size_t an, const char *b, std::size_t bn) {
  std::string out;
  out.reserve(std::max<std::size_t>(an + bn + 64, 120));
  out.append(a, an);
  out.append(b, bn);
  return out;
}
inline std::string operator+(const char *a, const std::string &b) { return cat_start(a, std::strlen(a), b.data(), b.size()); }
inline std::string operator+(const std::string &a, const char *b) { return cat_start(a.data(), a.size(), b, std::strlen(b)); }
inline std::string operator+(const std::string &a, const std::string &b) { return cat_start(a.data(), a.size(), b.data(), b.size()); }
