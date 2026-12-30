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
    const std::string stem = std::filesystem::path(path).stem().string();
    int depth = 0, guard = 0;
    bool comment = false, began = false, guarding = false;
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
        } else if (word == "include" && depth == guard) {
          size_t q = e;
          while (q < eol && text[q] != '"' && text[q] != '<') ++q;
          const size_t close = q < eol ? text.find(text[q] == '<' ? '>' : '"', q + 1) : std::string::npos;
          if (close < eol) {
            Line l{text.substr(q, close + 1 - q), at, next, 0};
            const std::string base = std::filesystem::path(l.name.substr(1, l.name.size() - 2)).stem().string();
            const bool own = l.name[0] == '"' && (stem == base || stem == base + "_test");
            l.priority = own ? 0 : priority_of(l.name);
            l.tail = l.name[0] == '"' && stem.size() > base.size() &&
                     stem.compare(stem.size() - base.size(), base.size(), base) == 0 &&
                     (stem[stem.size() - base.size() - 1] == '-' || stem[stem.size() - base.size() - 1] == '_');
            lines.push_back(std::move(l));
          }
        }
        began = true;
      } else if (!began) {
        first = next; /* past the file's leading comments */
      }
      at = next;
    }
  }

  /* Where clang-tidy's IncludeInserter, which the checks that add one use,
     puts `#include name` (angled): the C headers, then the others, then the
     quoted ones, each a block of its own. */
  bool has(const std::string &name) const {
    return std::any_of(lines.begin(), lines.end(), [&](const Line &l) { return l.name == name; });
  }

  std::pair<size_t, std::string> inserted(const std::string &name) const {
    auto kind = [](const std::string &n) {
      return n[0] != '<' ? 3 : n.size() > 3 && n.compare(n.size() - 3, 3, ".h>") == 0 ? 1 : 2;
    };
    const int wanted = kind(name);
    const std::string line = "#include " + name + "\n";
    size_t after = std::string::npos;
    for (const Line &l : lines) {
      if (l.priority == 0 || l.tail || kind(l.name) != wanted) continue;
      if (name < l.name) return {l.begin, line};
      after = l.end;
    }
    if (after != std::string::npos) return {after, line};
    for (const Line &l : lines) {
      if (l.priority == 0 || l.tail || kind(l.name) < wanted) after = l.end; /* 0: the main header */
    }
    if (after != std::string::npos) return {after, "\n" + line};
    for (const Line &l : lines) {
      if (l.priority != 0) return {l.begin, line + "\n"};
    }
    return {lines.empty() ? first : lines.back().end, line};
  }

  size_t offset_for(const std::string &name) const {
    const int priority = priority_of(name);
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
