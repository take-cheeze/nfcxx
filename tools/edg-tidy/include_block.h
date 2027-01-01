#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <vector>

namespace edgtidy {

/* Where clang's HeaderIncludes puts one: LLVM's categories (the file's own
   header, "quoted", then <angled> with the test frameworks), each in the order
   of the names; only the includes above the code and outside `#if` count. */
struct IncludeBlock {
  struct Line {
    std::string name; /* with its quotes or brackets */
    size_t begin = 0, end = 0;
    int priority = 0;
    bool tail = false; /* "emit.h" in x64-emit.cpp: the main header to IncludeInserter */
  };
  std::vector<Line> lines;
  size_t first = 0; /* where an include goes when there is none */
  /* Every include the compile reaches, wherever it stands: IncludeInserter,
     unlike HeaderIncludes, looks at all of them. */
  std::vector<Line> every;
  std::string stem, file;

  static int priority_of(const std::string &name) {
    for (const char *p : {"\"llvm/", "\"llvm-c/", "\"clang/", "\"clang-c/"}) {
      if (name.rfind(p, 0) == 0) return 2;
    }
    if (name[0] == '<') return 3;
    for (const char *p : {"\"gtest/", "\"gmock/", "\"isl/", "\"json/"}) {
      if (name.rfind(p, 0) == 0) return 3;
    }
    return 1;
  }

  IncludeBlock(const std::string &path, const std::string &text) {
    stem = std::filesystem::path(path).stem().string();
    file = std::filesystem::absolute(path).lexically_normal().string();
    int depth = 0, guard = 0;
    /* `over`: a directive ended the run of includes HeaderIncludes adds to. */
    bool comment = false, began = false, guarding = false, over = false;
    for (size_t at = 0; at < text.size();) {
      size_t eol = text.find('\n', at);
      eol = eol == std::string::npos ? text.size() : eol;
      const size_t next = std::min(eol + 1, text.size());
      size_t i = at;
      while (i < eol) {
        if (comment) {
          const size_t c = text.find("*/", i);
          if (c == std::string::npos || c >= eol) {
            i = eol;
          } else {
            comment = false;
            i = c + 2;
          }
        } else if (std::isspace(static_cast<unsigned char>(text[i]))) {
          ++i;
        } else if (text.compare(i, 2, "//") == 0) {
          i = eol;
        } else if (text.compare(i, 2, "/*") == 0) {
          comment = true;
          i += 2;
        } else {
          break;
        }
      }
      if (i < eol && text[i] != '#') break; /* the code starts */
      if (i < eol) {
        size_t w = i + 1;
        while (w < eol && std::isspace(static_cast<unsigned char>(text[w]))) ++w;
        size_t e = w;
        while (e < eol && (std::isalnum(static_cast<unsigned char>(text[e])) != 0 || text[e] == '_')) ++e;
        const std::string word = text.substr(w, e - w);
        const bool opening = (word == "ifndef" && !began) || (word == "define" && guarding && depth == 1) ||
                             (word == "pragma" && text.substr(e, eol - e).find("once") != std::string::npos);
        over |= word != "include" && !opening;
        if (word.rfind("if", 0) == 0) {
          guarding = !began && word == "ifndef";
          ++depth;
        } else if (word == "endif") {
          --depth;
        } else if (word == "define" && guarding && depth == 1) {
          guard = 1;
          first = next;
          guarding = false;
        } else if (word == "pragma" && text.substr(e, eol - e).find("once") != std::string::npos) {
          first = next;
        } else if (word == "include" && depth == guard && !over) {
          size_t q = e;
          while (q < eol && text[q] != '"' && text[q] != '<') ++q;
          const size_t close = q < eol ? text.find(text[q] == '<' ? '>' : '"', q + 1) : std::string::npos;
          if (close < eol) lines.push_back(line_of(stem, text.substr(q, close + 1 - q), at, next));
        }
        began = true;
      } else if (!began) {
        first = next; /* past the file's leading comments */
      }
      at = next;
    }
    /* Those behind a condition before the code, too. */
    later(stem, text);
  }

  static Line line_of(const std::string &stem, const std::string &name, size_t begin, size_t end) {
    Line l{name, begin, end, 0};
    const std::string base = std::filesystem::path(name.substr(1, name.size() - 2)).stem().string();
    const bool own = name[0] == '"' && (stem == base || stem == base + "_test");
    l.priority = own ? 0 : priority_of(name);
    l.tail = name[0] == '"' && stem.size() > base.size() &&
             stem.compare(stem.size() - base.size(), base.size(), base) == 0 &&
             (stem[stem.size() - base.size() - 1] == '-' || stem[stem.size() - base.size() - 1] == '_');
    return l;
  }

  /* Fills `every` from `from` on; branches for Windows and `#if 0` are skipped. */
  void later(const std::string &stem, const std::string &text) {
    std::vector<bool> dead; /* per open conditional */
    for (size_t at = 0; at < text.size();) {
      size_t eol = text.find('\n', at);
      eol = eol == std::string::npos ? text.size() : eol;
      const size_t next = std::min(eol + 1, text.size());
      size_t i = at;
      while (i < eol && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
      if (i < eol && text[i] == '#') {
        ++i;
        while (i < eol && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        size_t e = i;
        while (e < eol && std::isalpha(static_cast<unsigned char>(text[e])) != 0) ++e;
        const std::string word = text.substr(i, e - i);
        size_t c = e;
        while (c < eol && std::isspace(static_cast<unsigned char>(text[c]))) ++c;
        std::string cond = text.substr(c, eol - c);
        cond = cond.substr(0, cond.find("//"));
        while (!cond.empty() && std::isspace(static_cast<unsigned char>(cond.back()))) cond.pop_back();
        if (word == "if" || word == "ifdef" || word == "ifndef") {
          dead.push_back(word != "ifndef" && (cond == "0" || cond == "_WIN32" || cond == "_MSC_VER" ||
                                              cond == "defined(_WIN32)" || cond == "defined(_MSC_VER)"));
        } else if ((word == "else" || word == "elif") && !dead.empty()) {
          dead.back() = false;
        } else if (word == "endif" && !dead.empty()) {
          dead.pop_back();
        } else if (word == "include" && std::find(dead.begin(), dead.end(), true) == dead.end() && c < eol &&
                   (text[c] == '"' || text[c] == '<')) {
          const size_t close = text.find(text[c] == '<' ? '>' : '"', c + 1);
          if (close < eol) every.push_back(line_of(stem, text.substr(c, close + 1 - c), at, next));
        }
      }
      at = next;
    }
  }

  /* Where clang-tidy's IncludeInserter, which the checks that add one use,
     puts `#include name` (angled): the C headers, then the others, then the
     quoted ones, each a block of its own. */
  bool has(const std::string &name) const {
    return std::any_of(every.begin(), every.end(), [&](const Line &l) { return l.name == name; });
  }

  /* IncludeSorter's main include (which HeaderIncludes' priority 0 is not):
     the names without their extension and test suffix, one ending the other.
     `google` is IncludeStyle google or google-objc. */
  static std::string canonical(std::string n, bool google) {
    auto drop = [&n](const std::string &suffix) {
      if (n.size() < suffix.size() || n.compare(n.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
      n.resize(n.size() - suffix.size());
      return true;
    };
    for (const char *e : {".cc", ".cpp", ".c", ".h", ".hpp"}) {
      if (drop(e)) break;
    }
    if (!google) {
      drop("Test");
    } else {
      for (const char *e : {"_unittest", "_regtest", "_test"}) {
        if (drop(e)) break;
      }
    }
    return n;
  }

  bool is_main(const std::string &quoted, bool google) const {
    if (quoted[0] != '"') return false;
    const std::string self = canonical(file, google), other = canonical(quoted.substr(1, quoted.size() - 2), google);
    auto ends = [](const std::string &a, const std::string &b) {
      return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0;
    };
    if (ends(self, other) || ends(other, self)) return true;
    const size_t p = google ? other.find("/public/") : std::string::npos;
    if (p == std::string::npos) return false;
    const std::string rest = other.substr(p + 8);
    return ends(self, other.substr(0, p) + "/internal/" + rest) || ends(self, other.substr(0, p) + "/proto/" + rest);
  }

  std::pair<size_t, std::string> inserted(const std::string &name, bool google = false) const {
    auto kind = [](const std::string &n) {
      return n[0] != '<' ? 3 : n.size() > 3 && n.compare(n.size() - 3, 3, ".h>") == 0 ? 1 : 2;
    };
    const int wanted = kind(name);
    const std::string line = "#include " + name + "\n";
    size_t after = std::string::npos;
    for (const Line &l : every) {
      if (is_main(l.name, google) || kind(l.name) != wanted) continue;
      if (name < l.name) return {l.begin, line};
      after = l.end;
    }
    if (after != std::string::npos) return {after, line};
    for (const Line &l : every) {
      if (is_main(l.name, google) || kind(l.name) < wanted) after = l.end;
    }
    if (after != std::string::npos) return {after, "\n" + line};
    for (const Line &l : every) {
      if (!is_main(l.name, google)) return {l.begin, line + "\n"};
    }
    /* A file with no include gets one on its first line, set off by a blank one. */
    if (every.empty()) return {0, line + "\n"};
    return {every.back().end, line};
  }

  size_t offset_for(const std::string &name) const {
    const int priority = line_of(stem, name, 0, 0).priority;
    for (const Line &l : lines) {
      if (l.priority == priority && name < l.name) return l.begin;
    }
    /* After the last include of this category, or of an earlier one. */
    size_t offset = lines.empty() ? first : lines.front().begin;
    for (int p = 0; p <= priority; ++p) {
      for (const Line &l : lines) {
        if (l.priority == p) offset = l.end;
      }
    }
    return offset;
  }
};

}  // namespace edgtidy
