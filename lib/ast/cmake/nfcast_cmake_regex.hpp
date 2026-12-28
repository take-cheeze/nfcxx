// CMake's regular expressions (^ $ . [] * + ? | () and \), matched without recursion: std::regex recurses for each
// character, which overflows the stack on `.*` over a file read by file(READ).
#pragma once
#include <array>
#include <bitset>
#include <string>
#include <vector>

namespace nfcast {
namespace cmake {

class Regex {
 public:
  static constexpr std::size_t npos = std::string::npos;
  static constexpr int max_groups = 10;  // the whole match and \1..\9
  struct Match {
    std::array<std::size_t, 2 * max_groups> at;  // start and end of each group, npos for one that did not match
    int groups = 0;                              // the whole match and the pattern's groups (at most max_groups)
    bool matched(int k) const { return k < max_groups && at[2 * k] != npos && at[2 * k + 1] != npos; }
    std::size_t begin(int k = 0) const { return at[2 * k]; }
    std::size_t end(int k = 0) const { return at[2 * k + 1]; }
    std::string str(const std::string& in, int k = 0) const {
      return matched(k) ? in.substr(begin(k), end(k) - begin(k)) : std::string();
    }
  };

  Regex() = default;
  // false when the pattern is not a CMake regular expression
  bool compile(const std::string& pattern);
  // The first match that starts at or after `from`; ^ matches only at the start of `in`, $ only at its end.
  bool search(const std::string& in, Match& m, std::size_t from = 0) const;
  bool search(const std::string& in) const {
    Match m;
    return search(in, m);
  }

 private:
  enum Op { Char, Any, Set, Bol, Eol, Split, Jmp, Save, Accept };
  struct Inst {
    Op op;
    int x = 0, y = 0;  // Char: the character; Set: the set; Split: both targets, x preferred; Jmp: x; Save: the slot
  };
  struct Parser;
  std::vector<Inst> code_;
  std::vector<std::bitset<256>> sets_;
  int groups_ = 1;
};

}  // namespace cmake
}  // namespace nfcast
