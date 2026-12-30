#ifndef EDG_TIDY_TIER2_CHECKS_H
#define EDG_TIDY_TIER2_CHECKS_H

#include "config.h"
#include "diagnostic.h"

#include <string>
#include <vector>

namespace edgtidy {

/* The message of a semantic diagnostic that only takes back a token finding. */
inline constexpr const char *kWithdraw = "<withdraw>";
/* Not a finding: what the types say of the token check's one at this place. */
inline constexpr const char *kHint = "<hint>";

/* Pre-detects host GCC/libstdc++ include paths and version once (call before fork). */
void warmup_host_toolchain();

/* Runs all enabled Tier 2 (semantic EDG IL) checks on `buf.path`.
   `extra_flags` are compiler flags from compile_commands.json and/or `-- <args>`.
   `edg_base_dir` is the path to `edg-base` (for EDG's predefined macros & headers).
   `headers` are the headers to report besides `buf.path`; a header whose
   analysis crashed is added to `crashed`.
   Returns false if the front end found errors in the translation unit. */
bool run_tier2_checks(const SourceBuffer &buf,
                      bool is_cpp,
                      bool is_cuda,
                      const std::vector<std::string> &extra_flags,
                      const std::string &edg_base_dir,
                      const CheckFilter &filter,
                      const std::vector<std::string> &headers,
                      std::vector<Diagnostic> &out_diags,
                      std::vector<std::string> &crashed);

/* True if `filter` enables a check that needs the front end. */
bool any_semantic_check(const CheckFilter &filter);

}  // namespace edgtidy

#endif  // EDG_TIDY_TIER2_CHECKS_H
