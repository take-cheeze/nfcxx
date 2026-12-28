#ifndef EDG_TIDY_INCLUDE_CYCLE_H
#define EDG_TIDY_INCLUDE_CYCLE_H

/* misc-header-include-cycle: the #include directives, in the order the
   preprocessor reads them, that name a file which is already being read. */

#include <cstdint>
#include <string>
#include <vector>

namespace edgtidy {

struct IncludeCycle {
  std::string path; /* the file with the directive, resolved */
  uint32_t line = 0;
  uint32_t col = 0;
  std::string message;
  /* clang-tidy shows it whatever the header filter: a file of the cycle is
     included by the main file itself. */
  bool from_main = false;
};

/* `preprocessed` is the output of `-E -dI` for `main_file`; `ignored` is the
   IgnoredFilesList option. */
std::vector<IncludeCycle> find_include_cycles(const std::string &preprocessed, const std::string &main_file,
                                              const std::vector<std::string> &user_dirs,
                                              const std::vector<std::string> &system_dirs,
                                              const std::string &ignored);

}  // namespace edgtidy

#endif
