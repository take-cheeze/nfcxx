#ifndef EDG_TIDY_DIAGNOSTIC_H
#define EDG_TIDY_DIAGNOSTIC_H

#include <algorithm>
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
};

struct Diagnostic {
  std::string file;
  uint32_t line = 1;
  uint32_t col = 1;
  std::string check;
  std::string message;
  std::vector<FixIt> fixes;
  bool is_error = false;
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
};

class SourceBuffer {
 public:
  std::string path;
  std::string text;
  std::vector<size_t> line_offsets; /* 0-indexed: line_offsets[line-1] */
  std::unordered_map<uint32_t, std::vector<NolintRule>> nolints;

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
    if (it == nolints.end()) return false;
    for (const auto &rule : it->second) {
      if (rule.all) return true;
      for (const auto &pat : rule.checks) {
        if (pat == "*" || glob_match(pat, check)) return true;
      }
    }
    return false;
  }

 private:
  static std::string trim_sv(std::string_view sv) {
    size_t a = 0, b = sv.size();
    while (a < b && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n')) ++a;
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n')) --b;
    return std::string(sv.substr(a, b - a));
  }

  void parse_nolint_comment(std::string_view comment, uint32_t end_line) {
    size_t pos = 0;
    while ((pos = comment.find("NOLINT", pos)) != std::string_view::npos) {
      /* Ensure word boundary before NOLINT */
      if (pos > 0 && (std::isalnum(static_cast<unsigned char>(comment[pos - 1])) ||
                      comment[pos - 1] == '_')) {
        pos += 6;
        continue;
      }
      size_t after = pos + 6;
      uint32_t target_line = end_line;
      if (comment.substr(after, 8) == "NEXTLINE") {
        target_line = end_line + 1;
        after += 8;
      } else if (after < comment.size() &&
                 (std::isalnum(static_cast<unsigned char>(comment[after])) ||
                  comment[after] == '_')) {
        /* e.g. NOLINTBEGIN or unrelated identifier */
        pos = after;
        continue;
      }

      /* Skip optional spaces before '(' */
      size_t p = after;
      while (p < comment.size() && (comment[p] == ' ' || comment[p] == '\t')) ++p;

      NolintRule rule;
      if (p < comment.size() && comment[p] == '(') {
        size_t close = comment.find(')', p + 1);
        if (close != std::string_view::npos) {
          std::string_view inner = comment.substr(p + 1, close - (p + 1));
          size_t cur = 0;
          while (cur <= inner.size()) {
            size_t comma = inner.find(',', cur);
            std::string_view item =
                (comma == std::string_view::npos) ? inner.substr(cur) : inner.substr(cur, comma - cur);
            std::string trimmed = trim_sv(item);
            if (!trimmed.empty()) {
              if (trimmed == "*") rule.all = true;
              else rule.checks.push_back(trimmed);
            }
            if (comma == std::string_view::npos) break;
            cur = comma + 1;
          }
          pos = close + 1;
        } else {
          rule.all = true;
          pos = after;
        }
      } else {
        rule.all = true;
        pos = after;
      }
      nolints[target_line].push_back(std::move(rule));
    }
  }

  void scan_nolints() {
    nolints.clear();
    uint32_t line = 1;
    const size_t n = text.size();
    for (size_t i = 0; i < n; ) {
      char c = text[i];
      if (c == '\n') {
        ++line;
        ++i;
      } else if (c == '"' || c == '\'') {
        /* Skip normal string/char literals */
        char q = c;
        ++i;
        while (i < n && text[i] != q) {
          if (text[i] == '\\' && i + 1 < n) {
            if (text[i + 1] == '\n') ++line;
            i += 2;
          } else {
            if (text[i] == '\n') ++line;
            ++i;
          }
        }
        if (i < n) ++i;
      } else if (c == '/' && i + 1 < n && text[i + 1] == '/') {
        size_t start = i + 2;
        i += 2;
        while (i < n && text[i] != '\n') ++i;
        parse_nolint_comment(std::string_view(text.data() + start, i - start), line);
      } else if (c == '/' && i + 1 < n && text[i + 1] == '*') {
        size_t start = i + 2;
        i += 2;
        while (i + 1 < n && !(text[i] == '*' && text[i + 1] == '/')) {
          if (text[i] == '\n') ++line;
          ++i;
        }
        size_t end = i;
        if (i + 1 < n) i += 2;
        parse_nolint_comment(std::string_view(text.data() + start, end - start), line);
      } else {
        ++i;
      }
    }
  }
};

inline size_t apply_fixes(std::string &text, std::vector<FixIt> fixes) {
  if (fixes.empty()) return 0;
  std::sort(fixes.begin(), fixes.end(), [](const FixIt &a, const FixIt &b) {
    if (a.offset != b.offset) return a.offset < b.offset;
    return a.length < b.length;
  });
  std::vector<FixIt> non_overlapping;
  size_t last_end = 0;
  bool have_prev = false;
  for (const auto &f : fixes) {
    if (f.offset > text.size() || f.offset + f.length > text.size()) continue;
    if (have_prev && f.offset < last_end) continue;
    if (have_prev && f.offset == last_end && f.length == 0 && non_overlapping.back().length == 0 &&
        f.replacement == non_overlapping.back().replacement) {
      continue;
    }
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
