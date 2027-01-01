#ifndef EDG_TIDY_INCLUDE_CLEANER_H
#define EDG_TIDY_INCLUDE_CLEANER_H

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "diagnostic.h"

namespace edgtidy {

/* Another use of a name the check already reported: clang reports once per
   declaration, so it is reported too if it turns out to name another one. */
struct IncludeRepeat {
  std::string symbol;
  uint32_t ref_line = 0, ref_col = 0; /* where the qualified name starts */
  Diagnostic diag;
  bool first = false;
};

/* misc-include-cleaner for the main file `path` with the text `text`, from the
   output of the host compiler's `-E -dD -dI` on it. */
std::vector<Diagnostic> include_cleaner(const std::string &path, const std::string &text, const std::string &preprocessed,
                                        bool unused_includes, bool missing_includes,
                                        const std::string &ignore_headers,
                                        std::vector<IncludeRepeat> *uses = nullptr,
                                        const std::map<std::pair<uint32_t, uint32_t>, std::string> *refs = nullptr);

/* Whether `text` spells any of the names that check is about. */
bool may_use_test_case(const std::string &text);

/* google-upgrade-googletest-case, from the same preprocessor output: the
   macros, the type testing::TestCase and the members named with `case`. */
std::vector<Diagnostic> upgrade_googletest_case(const std::string &path, const std::string &text,
                                                const std::string &preprocessed);

}  // namespace edgtidy

#endif  // EDG_TIDY_INCLUDE_CLEANER_H
