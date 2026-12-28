// The matcher of nfcast_cmake_regex.hpp: the pattern compiles to a small program that runs as a Pike VM. All threads
// advance over the input together, in the order of preference that a backtracking matcher would try them (greedy
// repetition first), so the match and its groups are the ones CMake finds, in time linear in the input.
#include "nfcast_cmake_regex.hpp"

#include <utility>

namespace nfcast {
namespace cmake {

// A program fragment is a vector of instructions whose jump targets are relative to the instruction itself.
struct Regex::Parser {
  using Code = std::vector<Inst>;
  Regex& re;
  const std::string& p;
  std::size_t k = 0;
  bool ok = true;

  static void append(Code& a, const Code& b) { a.insert(a.end(), b.begin(), b.end()); }

  Code alternatives(int depth) {
    Code a = sequence(depth);
    while (ok && k < p.size() && p[k] == '|') {
      ++k;
      Code b = sequence(depth);
      Code r;
      r.push_back({Split, 1, static_cast<int>(a.size()) + 2});
      append(r, a);
      r.push_back({Jmp, static_cast<int>(b.size()) + 1});
      append(r, b);
      a = std::move(r);
    }
    return a;
  }

  Code sequence(int depth) {
    Code out;
    while (ok && k < p.size() && p[k] != '|' && !(p[k] == ')' && depth > 0)) append(out, repeated(depth));
    return out;
  }

  Code repeated(int depth) {
    Code a = atom(depth);
    while (ok && k < p.size() && (p[k] == '*' || p[k] == '+' || p[k] == '?')) {
      const char q = p[k++];
      const int n = static_cast<int>(a.size());
      Code r;
      if (q == '?') {
        r.push_back({Split, 1, n + 1});
        append(r, a);
      } else if (q == '*') {
        r.push_back({Split, 1, n + 2});
        append(r, a);
        r.push_back({Jmp, -(n + 1)});
      } else {
        r = a;
        r.push_back({Split, -n, 1});
      }
      a = std::move(r);
    }
    return a;
  }

  Code atom(int depth) {
    const char c = p[k++];
    switch (c) {
      case '^': return {{Bol}};
      case '$': return {{Eol}};
      case '.': return {{Any}};
      case '*':
      case '+':
      case '?':
      case ')': ok = false; return {};
      case '(': {
        const int g = re.groups_++;
        Code in = alternatives(depth + 1);
        if (k >= p.size() || p[k] != ')') {
          ok = false;
          return {};
        }
        ++k;
        if (g >= max_groups) return in;
        Code r{{Save, 2 * g}};
        append(r, in);
        r.push_back({Save, 2 * g + 1});
        return r;
      }
      case '[': return set();
      case '\\':
        if (k >= p.size()) {
          ok = false;
          return {};
        }
        return {{Char, static_cast<unsigned char>(p[k++])}};
      default: return {{Char, static_cast<unsigned char>(c)}};
    }
  }

  // [...]: a backslash is an ordinary character, and a ']' right after '[' or '[^' is a member
  Code set() {
    std::bitset<256> s;
    bool negate = k < p.size() && p[k] == '^';
    if (negate) ++k;
    bool first = true;
    while (k < p.size() && (first || p[k] != ']')) {
      first = false;
      unsigned char lo = static_cast<unsigned char>(p[k++]);
      if (k + 1 < p.size() && p[k] == '-' && p[k + 1] != ']') {
        unsigned char hi = static_cast<unsigned char>(p[k + 1]);
        k += 2;
        if (hi < lo) ok = false;
        for (int c = lo; c <= hi; ++c) s.set(static_cast<std::size_t>(c));
      } else {
        s.set(lo);
      }
    }
    if (k >= p.size()) {
      ok = false;
      return {};
    }
    ++k;
    if (negate) s.flip();
    re.sets_.push_back(s);
    return {{Set, static_cast<int>(re.sets_.size()) - 1}};
  }
};

bool Regex::compile(const std::string& pattern) {
  code_.clear();
  sets_.clear();
  groups_ = 1;
  Parser ps{*this, pattern};
  Parser::Code body = ps.alternatives(0);
  if (!ps.ok || ps.k != pattern.size()) return false;
  code_.push_back({Save, 0});
  code_.insert(code_.end(), body.begin(), body.end());
  code_.push_back({Save, 1});
  code_.push_back({Accept});
  for (std::size_t i = 0; i < code_.size(); ++i) {  // relative targets to absolute ones
    if (code_[i].op == Split || code_[i].op == Jmp) code_[i].x += static_cast<int>(i);
    if (code_[i].op == Split) code_[i].y += static_cast<int>(i);
  }
  return true;
}

bool Regex::search(const std::string& in, Match& m, std::size_t from) const {
  if (code_.empty() || from > in.size()) return false;
  using Caps = decltype(Match::at);
  struct Threads {
    std::vector<int> pc;
    std::vector<Caps> caps;
    std::size_t n = 0;
  };
  Threads a, b, *cur = &a, *next = &b;
  for (Threads* t : {&a, &b}) {
    t->pc.resize(code_.size());
    t->caps.resize(code_.size());
  }
  std::vector<std::size_t> seen(code_.size(), npos);  // the position at which an instruction was last added
  struct Job {
    int pc;           // the instruction to add, or -1: put `old` back into `slot`
    int slot = 0;
    std::size_t old = 0;
  };
  std::vector<Job> jobs;
  Caps caps;
  // adds the thread at pc, following jumps, splits (preferred target first) and saves
  auto add = [&](Threads& t, int start, std::size_t at) {
    jobs.push_back({start});
    while (!jobs.empty()) {
      const Job j = jobs.back();
      jobs.pop_back();
      if (j.pc < 0) {
        caps[static_cast<std::size_t>(j.slot)] = j.old;
        continue;
      }
      const std::size_t pc = static_cast<std::size_t>(j.pc);
      if (seen[pc] == at) continue;
      seen[pc] = at;
      const Inst& i = code_[pc];
      switch (i.op) {
        case Jmp: jobs.push_back({i.x}); break;
        case Split:
          jobs.push_back({i.y});
          jobs.push_back({i.x});
          break;
        case Save:
          jobs.push_back({-1, i.x, caps[static_cast<std::size_t>(i.x)]});
          caps[static_cast<std::size_t>(i.x)] = at;
          jobs.push_back({j.pc + 1});
          break;
        case Bol:
          if (at == 0) jobs.push_back({j.pc + 1});
          break;
        case Eol:
          if (at == in.size()) jobs.push_back({j.pc + 1});
          break;
        default:
          t.pc[t.n] = j.pc;
          t.caps[t.n] = caps;
          ++t.n;
      }
    }
  };

  // the literal that every match starts with, if there is one: positions without it are skipped
  const int lead = code_.size() > 1 && code_[1].op == Char ? code_[1].x : -1;
  bool found = false;
  for (std::size_t at = from;; ++at) {
    if (!found) {
      if (cur->n == 0 && lead >= 0) {
        at = in.find(static_cast<char>(lead), at);
        if (at == npos) break;
      }
      caps.fill(npos);
      add(*cur, 0, at);  // a match may start here: preferred less than the ones that started earlier
    }
    if (cur->n == 0 && found) break;
    next->n = 0;
    const int c = at < in.size() ? static_cast<unsigned char>(in[at]) : -1;
    for (std::size_t t = 0; t < cur->n; ++t) {
      const Inst& i = code_[static_cast<std::size_t>(cur->pc[t])];
      if (i.op == Accept) {
        m.at = cur->caps[t];
        found = true;
        break;  // the threads after this one are preferred less
      }
      const bool take = c >= 0 && (i.op == Any || (i.op == Char && c == i.x) ||
                                   (i.op == Set && sets_[static_cast<std::size_t>(i.x)][static_cast<std::size_t>(c)]));
      if (take) {
        caps = cur->caps[t];
        add(*next, cur->pc[t] + 1, at + 1);
      }
    }
    std::swap(cur, next);
    if (at >= in.size()) break;
  }
  if (found) m.groups = groups_ < max_groups ? groups_ : max_groups;
  return found;
}

}  // namespace cmake
}  // namespace nfcast
