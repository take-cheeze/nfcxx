#ifndef EDG_TIDY_DIAGNOSTIC_H
#define EDG_TIDY_DIAGNOSTIC_H

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace edgtidy {

struct FixIt {
  size_t offset = 0;
  size_t length = 0;
  std::string replacement;
  std::string file = {}; /* empty: the diagnostic's own file */
};

struct Diagnostic {
  std::string file;
  uint32_t line = 1;
  uint32_t col = 1;
  std::string check;
  std::string message;
  std::vector<FixIt> fixes;
  bool is_error = false;
  const char *not_alias = nullptr; /* an alias whose own options would not report this one */
  const char *only_alias = nullptr; /* an alias that reports this one when the check itself does not */
  bool typed = false;             /* the message was chosen from the types */
  std::string hint;               /* what the fix writes, from the types */
};

inline bool glob_match(std::string_view pat, std::string_view str) {
  size_t p = 0, s = 0, star_p = std::string_view::npos, star_s = 0;
  while (s < str.size()) {
    if (p < pat.size() && (pat[p] == '?' || pat[p] == str[s])) {
      ++p;
      ++s;
    } else if (p < pat.size() && pat[p] == '*') {
      star_p = p++;
      star_s = s;
    } else if (star_p != std::string_view::npos) {
      p = star_p + 1;
      s = ++star_s;
    } else {
      return false;
    }
  }
  while (p < pat.size() && pat[p] == '*') ++p;
  return p == pat.size();
}

struct NolintRule {
  bool all = false;
  std::vector<std::string> checks;

  bool matches(const std::string &check) const {
    if (all) return true;
    for (const auto &pat : checks) {
      if (glob_match(pat, check)) return true;
    }
    return false;
  }
};

/* A BEGIN..END block of suppressions, both lines included. */
struct NolintBlock {
  uint32_t begin = 0, end = 0;
  NolintRule rule;
};

struct NolintError {
  uint32_t line = 0, col = 0;
  std::string message;
};

class SourceBuffer {
 public:
  std::string path;
  std::string text;
  std::vector<size_t> line_offsets; /* 0-indexed: line_offsets[line-1] */
  std::unordered_map<uint32_t, std::vector<NolintRule>> nolints;
  std::vector<NolintBlock> nolint_blocks;
  std::vector<NolintError> nolint_errors; /* unmatched BEGIN / END directives */

  bool load(const std::string &file_path) {
    path = file_path;
    std::ifstream in(file_path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    text = ss.str();
    build_index();
    scan_nolints();
    return true;
  }

  void build_index() {
    line_offsets.clear();
    line_offsets.push_back(0);
    for (size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\n') {
        line_offsets.push_back(i + 1);
      }
    }
  }

  uint32_t line_count() const { return static_cast<uint32_t>(line_offsets.size()); }

  size_t offset_of(uint32_t line, uint32_t col) const {
    if (line == 0) line = 1;
    if (line > line_offsets.size()) return text.size();
    size_t base = line_offsets[line - 1];
    size_t off = base + (col > 0 ? col - 1 : 0);
    return off > text.size() ? text.size() : off;
  }

  std::string_view line_text(uint32_t line) const {
    if (line == 0 || line > line_offsets.size()) return {};
    size_t start = line_offsets[line - 1];
    size_t end = (line < line_offsets.size()) ? line_offsets[line] : text.size();
    while (end > start && (text[end - 1] == '\n' || text[end - 1] == '\r')) --end;
    return std::string_view(text.data() + start, end - start);
  }

  std::string line_indent(uint32_t line) const {
    auto sv = line_text(line);
    size_t i = 0;
    while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t')) ++i;
    return std::string(sv.substr(0, i));
  }

  bool is_suppressed(uint32_t line, const std::string &check) const {
    auto it = nolints.find(line);
    if (it != nolints.end()) {
      for (const auto &rule : it->second) {
        if (rule.matches(check)) return true;
      }
    }
    for (const auto &block : nolint_blocks) {
      if (line >= block.begin && line <= block.end && block.rule.matches(check)) return true;
    }
    return false;
  }

 private:
  /* The check list of a directive; negative globs are ignored, as clang-tidy does. */
  static NolintRule parse_nolint_list(std::string_view inner) {
    NolintRule rule;
    size_t cur = 0;
    while (cur <= inner.size()) {
      size_t comma = inner.find(',', cur);
      if (comma == std::string_view::npos) comma = inner.size();
      size_t a = cur, b = comma;
      while (a < b && (inner[a] == ' ' || inner[a] == '\t' || inner[a] == '\r')) ++a;
      while (b > a && (inner[b - 1] == ' ' || inner[b - 1] == '\t' || inner[b - 1] == '\r')) --b;
      if (b > a && inner[a] != '-') rule.checks.emplace_back(inner.substr(a, b - a));
      cur = comma + 1;
    }
    return rule;
  }

  /* clang-tidy takes NOLINT anywhere in a line, in a comment or not. */
  void scan_nolints() {
    nolints.clear();
    nolint_blocks.clear();
    nolint_errors.clear();
    struct Open {
      std::string key;
      uint32_t line, col;
      NolintRule rule;
    };
    std::vector<Open> open;
    uint32_t line = 1;
    for (size_t pos = text.find("NOLINT"); pos != std::string::npos;
         pos = text.find("NOLINT", pos + 6)) {
      while (line < line_offsets.size() && line_offsets[line] <= pos) ++line;
      size_t p = pos + 6;
      while (p < text.size() && std::isalpha(static_cast<unsigned char>(text[p]))) ++p;
      const std::string_view word(text.data() + pos + 6, p - pos - 6);
      if (!(word.empty() || word == "NEXTLINE" || word == "BEGIN" || word == "END")) continue;
      NolintRule rule;
      rule.all = true;
      std::string key; /* BEGIN and END pair up by the list as written */
      if (p < text.size() && text[p] == '(') {
        size_t close = text.find_first_of(")\n", p + 1);
        if (close != std::string::npos && text[close] == ')') {
          const std::string_view inner(text.data() + p + 1, close - p - 1);
          rule = parse_nolint_list(inner);
          key = "(" + std::string(inner) + ")";
        }
      }
      const uint32_t col = static_cast<uint32_t>(pos - line_offsets[line - 1] + 1);
      if (word.empty()) {
        nolints[line].push_back(std::move(rule));
      } else if (word == "NEXTLINE") {
        nolints[line + 1].push_back(std::move(rule));
      } else if (word == "BEGIN") {
        open.push_back({key, line, col, std::move(rule)});
      } else {
        size_t i = open.size();
        while (i > 0 && open[i - 1].key != key) --i;
        if (i == 0) {
          nolint_errors.push_back(
              {line, col, "unmatched 'NOLINT" "END' comment without a previous 'NOLINT" "BEGIN' comment"});
        } else {
          nolint_blocks.push_back({open[i - 1].line, line, open[i - 1].rule});
          open.erase(open.begin() + static_cast<std::ptrdiff_t>(i - 1));
        }
      }
    }
    for (const auto &o : open) {
      nolint_errors.push_back(
          {o.line, o.col, "unmatched 'NOLINT" "BEGIN' comment without a subsequent 'NOLINT" "END' comment"});
    }
  }
};

inline size_t apply_fixes(std::string &text, std::vector<FixIt> fixes) {
  if (fixes.empty()) return 0;
  std::stable_sort(fixes.begin(), fixes.end(), [](const FixIt &a, const FixIt &b) {
    if (a.offset != b.offset) return a.offset < b.offset;
    return a.length < b.length;
  });
  std::vector<FixIt> non_overlapping;
  size_t last_end = 0;
  bool have_prev = false;
  for (const auto &f : fixes) {
    if (f.offset > text.size() || f.offset + f.length > text.size()) continue;
    if (have_prev && f.offset < last_end) continue;
    non_overlapping.push_back(f);
    last_end = f.offset + f.length;
    have_prev = true;
  }
  for (auto it = non_overlapping.rbegin(); it != non_overlapping.rend(); ++it) {
    text.replace(it->offset, it->length, it->replacement);
  }
  return non_overlapping.size();
}

inline std::string format_diagnostic(const Diagnostic &d) {
  std::ostringstream ss;
  ss << d.file << ":" << d.line << ":" << d.col << ": "
     << (d.is_error ? "error: " : "warning: ")
     << d.message << " [" << d.check << "]";
  return ss.str();
}

}  // namespace edgtidy

#endif  // EDG_TIDY_DIAGNOSTIC_H
