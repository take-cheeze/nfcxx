#ifndef EDG_TIDY_INCLUDE_CLEANER_H
#define EDG_TIDY_INCLUDE_CLEANER_H

#include <string>
#include <vector>

#include "diagnostic.h"

namespace edgtidy {

/* misc-include-cleaner for the main file `path` with the text `text`, from the
   output of the host compiler's `-E -dD -dI` on it. */
std::vector<Diagnostic> include_cleaner(const std::string &path, const std::string &text, const std::string &preprocessed,
                                        bool unused_includes, bool missing_includes,
                                        const std::string &ignore_headers);

/* Whether `text` spells any of the names that check is about. */
bool may_use_test_case(const std::string &text);

/* google-upgrade-googletest-case, from the same preprocessor output: the
   macros, the type testing::TestCase and the members named with `case`. */
std::vector<Diagnostic> upgrade_googletest_case(const std::string &path, const std::string &text,
                                                const std::string &preprocessed);

}  // namespace edgtidy

#endif  // EDG_TIDY_INCLUDE_CLEANER_H
