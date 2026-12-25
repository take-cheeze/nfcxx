#!/usr/bin/env ruby
# The front end's reproducibility patches (be/nfcxx_repro.h, docs/notes/reproducible.md), its stack limit
# and a fix of its constant evaluation, for the two builds of EDG:
#   scripts/edg-repro.rb FROM TO
# writes TO/fe_init.c, TO/macro.c and TO/interpret.c, patched copies of FROM's, and TO/nfcxx_repro.h. A file of TO that is there
# already is patched as it is (scripts/setup-pathb.sh has made other edits to it) unless --fresh is given, which always starts
# from FROM's. A file whose text does not change is not written, so that a rerun rebuilds nothing.
fresh = ARGV.delete("--fresh")
from, to = ARGV
abort "usage: edg-repro.rb [--fresh] FROM TO" unless to
root = File.expand_path("..", __dir__)

write = lambda do |path, text|
  next if !File.symlink?(path) && File.file?(path) && File.binread(path) == text
  File.unlink(path) if File.symlink?(path)
  File.binwrite(path, text)
end
edit = lambda do |file, edits|
  target = "#{to}/#{file}"
  text = File.binread(!fresh && File.file?(target) && !File.symlink?(target) ? target : "#{from}/#{file}")
  [["BEGIN_EDG_NAMESPACE\n", %(#include "nfcxx_repro.h"\n\nBEGIN_EDG_NAMESPACE\n)], *edits].each do |old, new|
    n = text.scan(old).size
    abort "edg-repro: patch of #{file}: #{n} matches, expected 1, of #{old.inspect}" unless n == 1
    text = text.sub(old) { new }
  end
  write.call(target, text)
end
physical = lambda do |pos|
  "    a_line_number physical_line;\n    a_boolean physical_end;\n" \
  "    a_source_file_ptr physical = source_file_for_seq(#{pos}, &physical_line, &physical_end, /*physical_line=*/TRUE);\n"
end

# A deep template recursion (up to 900, setup-pathb.sh and edg-repro.cmake) needs more than the usual 8 MB: as g++ does, the front end
# raises its own limit. Linux grows the main thread's stack to the limit of the moment, and leaves at least 128 MB for it.
stack = <<~'C'
  #ifdef __linux__
  #include <sys/resource.h>
  __attribute__((constructor)) static void nfcxx_raise_stack_limit(void)
  {
    struct rlimit lim;
    rlim_t want = (rlim_t)120 << 20;
    if (getrlimit(RLIMIT_STACK, &lim) != 0 || lim.rlim_cur == RLIM_INFINITY || lim.rlim_cur >= want) return;
    lim.rlim_cur = lim.rlim_max == RLIM_INFINITY || lim.rlim_max > want ? want : lim.rlim_max;
    setrlimit(RLIMIT_STACK, &lim);
  }
  #endif

C
write.call("#{to}/nfcxx_repro.h", File.binread("#{root}/be/nfcxx_repro.h"))
edit.call("fe_init.c", [
  [%(#include "nfcxx_repro.h"\n\n), %(#include "nfcxx_repro.h"\n\n#{stack})],
  ["  time_str = ctime(&timer);\n", "  time_str = nfcxx_date_time(&timer);\n"]])
edit.call("macro.c", [
  ["          result_name = curr_translation_unit->source_file->file_name;\n",
   "          result_name = curr_translation_unit->source_file->file_name;\n" \
   "          result_name = nfcxx_macro_name(result_name, result_name);\n"],
  ["          if (macro_symbol == file_macro_symbol) {\n            result_name = file_name;\n",
   "          if (macro_symbol == file_macro_symbol) {\n#{physical.call("start_pos.seq").gsub(/^/, "        ")}" \
   "            result_name = nfcxx_macro_name(file_name, physical == NULL ? NULL : physical->file_name);\n"]])
edit.call("interpret.c", [
  # constant evaluation: a scope that fills its storage block goes on in a new one, and keeps its pending destructions and its large
  # blocks. EDG dropped both: destructors did not run, and a constructor whose objects they were ended in a crash.
  ["    /* The current block is the last block: Allocate a new one. */\n    alloc_constexpr_stack_block(sss);\n",
   "    /* The current block is the last block: Allocate a new one. */\n    a_byte                   *large_blocks = sss->large_blocks;\n" \
   "    a_constexpr_destruction  *destructions = sss->destructions;\n    alloc_constexpr_stack_block(sss);\n" \
   "    sss->large_blocks = large_blocks;\n    sss->destructions = destructions;\n"],
  ["  do_constexpr_write_cstring(ips, full_name, result_storage, p_result);\n",
   "  {\n#{physical.call("use_pos->seq")}" \
   "    a_const_char *own = physical == NULL ? NULL : physical->full_name != NULL ? physical->full_name : physical->file_name;\n" \
   "    full_name = nfcxx_macro_name(full_name, own);\n  }\n" \
   "  do_constexpr_write_cstring(ips, full_name, result_storage, p_result);\n"]])
