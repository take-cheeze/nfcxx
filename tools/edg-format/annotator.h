#ifndef EDG_FORMAT_ANNOTATOR_H
#define EDG_FORMAT_ANNOTATOR_H

#include "style.h"
#include "unwrapped_line.h"

namespace edgfmt {

/* Classifies ambiguous tokens (*, &, <, >, :, unary/binary ops, casts, C++26
   reflection ^^ / [: :], CUDA <<< >>>) and computes SpaceRequiredBefore,
   CanBreakBefore, MustBreakBefore, and SplitPenalty for every token in `line`. */
void annotate_line(UnwrappedLine &line, const FormatStyle &style);

} // namespace edgfmt

#endif // EDG_FORMAT_ANNOTATOR_H
