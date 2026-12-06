- mrbbc lowers File, Dir and FileUtils class methods called on the constants, with CRuby 4.0's values and Errno messages:
  `File.dirname`, `basename` with a suffix, `join`, `split`, `expand_path`, `absolute_path` and `absolute_path?` without a
  host, and with the libuv runtime `File.size`, `size?`, `zero?`, `symlink?`, `delete`/`unlink`, `rename`, `chmod`,
  `readlines`, `Dir.pwd`, `entries`, `children`, `empty?`, `mkdir`, `rmdir`, `glob` and `Dir[]` (braces, `**`, sorted as
  CRuby's), and `FileUtils.mkdir_p`, `rm_rf`, `rm_r`, `rm_f`, `rm`, `touch`, `mkdir`, `mv`, `cp` and `pwd`; before, these
  were run-time refusals (and `File.join(a, b)` an arity error). `File.exists?` is CRuby 4.0's NoMethodError.
- `File.open` with a writing mode, open(2) flags (`File::CREAT | File::RDWR`) or permission bits opens the file on its
  descriptor: `write`, `puts`, `print`, `read`, `flock`, `fsync`, `fileno`, `chmod`, closed when the block returns, breaks
  or raises; a File read whole has `readline`, and `File::LOCK_EX` and the other open/flock constants are the host's.
