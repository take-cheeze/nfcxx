#ifndef EDG_TIDY_TIER1_CHECKS_H
#define EDG_TIDY_TIER1_CHECKS_H

#include <string>
#include <unordered_set>
#include <vector>
#include "config.h"
#include "diagnostic.h"
#include "edg_tidy_bridge.h"

#include <vector>

namespace edgtidy {

/* The C++ standard of `-std=`: some checks only apply from C++20 on. 0: none given. */
inline int edg_tidy_cxx_year = 0;
/* -std names a standard before C++17: static_assert takes a message. */
inline bool edg_tidy_cxx_pre17 = false;
/* Whether `-fopenmp` was given: without it an OpenMP pragma is ignored. */
inline bool edg_tidy_openmp = false;
/* Whether the semantic pass runs too. */
inline bool edg_tidy_semantic_run = false;

/* Some enabled check has a token form for a run without the semantic pass. */
bool token_fallback(const CheckFilter &filter);

/* Runs all enabled Tier 1 (fast raw-lexer) checks on the EDG token stream. */
void run_tier1_checks(const SourceBuffer &buf,
                      const EdgRawToken *tokens,
                      size_t count,
                      bool is_cpp,
                      const CheckFilter &filter,
                      std::vector<Diagnostic> &out_diags,
                      const std::unordered_set<std::string> &header_macros = {});

}  // namespace edgtidy

#endif  // EDG_TIDY_TIER1_CHECKS_H
