- `__FILE__`, `__builtin_FILE()` and `std::source_location::file_name()` are the names as the command line gave them, as with g++, not absolute paths.
- `-g` was dropped on Path B for a command that the driver's fast plan does not take (`-g -flto`, `-g --cache=DIR`).
- A failure of `scripts/pathb-ldrt.rb` is reported, instead of an empty file name on the link line, and "the setup could not be planned"
  says why.
