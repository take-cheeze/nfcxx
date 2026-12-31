#ifndef EDG_TIDY_MACROS_H
#define EDG_TIDY_MACROS_H

#include <cstdint>
#include <string>
#include <vector>

#include "diagnostic.h"

namespace edgtidy {

/* A macro invocation of `path` as the front end saw it, ends included. */
void note_macro_range(const std::string &path, uint32_t line, uint32_t col, uint32_t end_line, uint32_t end_col);

/* Drops the findings of `buf` that a check's IgnoreMacros option leaves out. */
void ignore_macros(const SourceBuffer &buf, std::vector<Diagnostic> &diags);

/* For the checks whose IgnoreMacros the configuration turns off: the file with
   its own macros expanded, and where each byte of it was written. */
struct Expansion {
  std::string text;
  std::vector<size_t> origin; /* the offset in the file */
  std::vector<bool> expanded;
};
Expansion expand_file_macros(const SourceBuffer &buf);

/* Whether `check` leaves macros out by default and was told not to. */
bool wants_macro_bodies(const std::string &check);

}  // namespace edgtidy

#endif  // EDG_TIDY_MACROS_H
