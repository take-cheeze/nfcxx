#ifndef EDG_TIDY_FIXES_H
#define EDG_TIDY_FIXES_H

/* clang-tidy's fix-its for diagnostics that were found without one: the edit
   is read off the code tokens at the diagnostic's position. */

#include <vector>

#include "diagnostic.h"
#include "ext.h"

namespace edgtidy {

bool wants_synthesized_fix(const std::string &check);
void synthesize_fixes(const SourceBuffer &buf, const std::vector<Tok> &code, std::vector<Diagnostic> &diags);

}  // namespace edgtidy

#endif
