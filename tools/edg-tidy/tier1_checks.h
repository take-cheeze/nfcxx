#ifndef EDG_TIDY_TIER1_CHECKS_H
#define EDG_TIDY_TIER1_CHECKS_H

#include "config.h"
#include "diagnostic.h"
#include "edg_tidy_bridge.h"

#include <vector>

namespace edgtidy {

/* Runs all enabled Tier 1 (fast raw-lexer) checks on the EDG token stream. */
void run_tier1_checks(const SourceBuffer &buf,
                      const EdgRawToken *tokens,
                      size_t count,
                      bool is_cpp,
                      const CheckFilter &filter,
                      std::vector<Diagnostic> &out_diags);

}  // namespace edgtidy

#endif  // EDG_TIDY_TIER1_CHECKS_H
