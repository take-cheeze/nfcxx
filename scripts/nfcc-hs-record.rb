#!/usr/bin/env ruby
# The C compiler that scripts/nfcc-hs.rb gives mhs (its "environment" target reads CC): it compiles nothing. It records the
# command mhs would run to build the executable, one argument per line, in $NFCC_HS_RECORD/argv, and copies the program's C
# (the temporary file after the runtime's eval.c or eval.o, which mhs removes when this returns) to $NFCC_HS_RECORD/prog.c.
# The driver takes from the record what mhs would add for the program's packages: their include/ directories, their
# cbits/*.c files and their link options (docs/notes/haskell.md).
require "fileutils"

dir = ENV.fetch("NFCC_HS_RECORD")
File.write(File.join(dir, "argv"), ARGV.map { |a| "#{a}\n" }.join)
i = ARGV.index { |a| %w[eval.c eval.o].include?(File.basename(a)) }
abort "nfcc-hs-record: no eval.c or eval.o on mhs's C command" unless i && ARGV[i + 1]&.end_with?(".c")
FileUtils.cp(ARGV[i + 1], File.join(dir, "prog.c"))
