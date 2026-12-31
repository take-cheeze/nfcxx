// Plain scans for the word and macro-definition regexes the checks ran once
// per finding: building and running std::regex over a whole file for each was
// most of the time on a file with many findings.
#pragma once

#include <cctype>
#include <string_view>

namespace edgtidy {

inline bool scan_word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

inline bool all_word_chars(std::string_view s) {
  for (const char c : s) {
    if (!scan_word_char(c)) return false;
  }
  return !s.empty();
}

/* `\bword\b`, for a `word` of word characters only. */
inline bool has_word(std::string_view text, std::string_view word) {
  for (size_t p = text.find(word); p != std::string_view::npos; p = text.find(word, p + 1)) {
    const size_t e = p + word.size();
    if ((p == 0 || !scan_word_char(text[p - 1])) && (e == text.size() || !scan_word_char(text[e]))) return true;
  }
  return false;
}

/* `#[ \t]*define[ \t]+name\b`, for a `name` of word characters only. */
inline bool defines_macro(std::string_view text, std::string_view name) {
  auto blank = [](char c) { return c == ' ' || c == '\t'; };
  for (size_t p = text.find(name); p != std::string_view::npos; p = text.find(name, p + 1)) {
    const size_t e = p + name.size();
    if (e < text.size() && scan_word_char(text[e])) continue;
    size_t q = p;
    while (q > 0 && blank(text[q - 1])) --q;
    if (q == p || q < 6 || text.compare(q - 6, 6, "define") != 0) continue;
    q -= 6;
    while (q > 0 && blank(text[q - 1])) --q;
    if (q > 0 && text[q - 1] == '#') return true;
  }
  return false;
}

}  // namespace edgtidy
