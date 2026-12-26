#ifndef EDG_FORMAT_FORMATTER_H
#define EDG_FORMAT_FORMATTER_H

#include "style.h"
#include "unwrapped_line.h"

#include <cstdint>
#include <string>
#include <vector>

namespace edgfmt {

struct LineRange {
  uint32_t start = 1; /* 1-based inclusive */
  uint32_t end = 0;   /* 1-based inclusive */
};

/* Formats a list of UnwrappedLines into the final formatted C/C++ source.
   If `ranges` is non-empty, only lines overlapping at least one LineRange are
   reformatted; all other lines are preserved byte-for-byte from `orig_src`. */
std::string format_lines(std::vector<UnwrappedLine> &lines, const FormatStyle &style,
                         const std::string &orig_src = "",
                         const std::vector<LineRange> &ranges = {});

} // namespace edgfmt

#endif // EDG_FORMAT_FORMATTER_H
