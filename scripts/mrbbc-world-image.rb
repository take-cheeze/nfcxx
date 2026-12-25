#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-world-image.rb SCRIPT -o IMAGE --entry Owner#name [--ir FILE] [--embed FILE.c] [--gems=GEM,...] [--without-gem=GEM ...]
#                      [-- ARGS...]
#
# The world image of a Ruby program (docs/notes/mrbbc-world-image.md): the program runs in nfcast-rb (lib/ast/rb) until its
# entry starts (Owner#name, Owner.name, or name for a method of Object), and the runtime writes the world its boot made (the
# classes, methods, constants, globals and the heap they reach) and the entry's call to IMAGE. A compiled program of the same
# IR then starts from the image (MRBBC_WORLD_RESTORE=IMAGE, or the image linked in with --embed) and runs the entry at once,
# without its boot.
#
#   --ir FILE      also writes the IR the image was taken from: build the restored program from it (the image names the
#                  program's method and block numbers, which are those of this IR); the image records its SHA-256, which
#                  MRBBC_WORLD_RESTORE_PROGRAM checks at the restore
#   --embed FILE.c writes the image as C (mrbbc_world_image, mrbbc_world_image_size): linked into the program, it is restored
#                  at the start (MRBBC_WORLD_RESTORE=0 runs the boot instead)
#   --gems, --without-gem  the build's gems, as mrbbc_lower takes them
#
# The program's output during the boot is its own (stdout). The image is taken in the value layout 8 (nfcast-rb's); for
# another layout, take it with the compiled program lowered with --world-enter (MRBBC_WORLD_IMAGE=IMAGE
# MRBBC_WORLD_DUMP_AT=ENTRY ./program). Exit status: 0 with the image written, 3 when the runtime refused the world (the reason
# on stderr: what an image cannot hold), 1 when the entry was never called or a step failed.
#
# Tools: MRBC, MRBBC_LOWER and NFCAST_RB, as scripts/mrbbc-world-dump.rb takes them.
require 'digest'
require 'optparse'
require_relative 'mrbbc-world-dump'

module MrbbcWorldImage
  module_function

  # the image as a C file: its bytes and their count, the weak symbols mrbbc_world_start looks for (mrbrt.c). The bytes are
  # string literals (printable ASCII as itself, the rest as 3-digit octal escapes; no '?', for trigraphs), which a C compiler
  # reads many times faster than a list of numbers: the 9 MB image of optcarrot compiles in about a second, not 12. The
  # array has the bytes' count, so the literal's terminating NUL is not part of it (C99 6.7.8p14).
  def c_source(bytes, name)
    out = +"/* the world image of #{name} (scripts/mrbbc-world-image.rb): linked into the program, it is restored at its start */\n"
    out << "const unsigned long mrbbc_world_image_size = #{bytes.bytesize}UL;\n"
    if bytes.empty?
      out << "const unsigned char mrbbc_world_image[1] = {0};\n"
    else
      out << "const unsigned char mrbbc_world_image[#{bytes.bytesize}] =\n"
      bytes.each_byte.each_slice(64) { |line| out << '  "' << line.map { |b| C_BYTE[b] }.join << "\"\n" }
      out << ";\n"
    end
  end

  C_BYTE = Array.new(256) { |b| b.between?(0x20, 0x7e) && !'"\\?'.include?(b.chr) ? b.chr : format('\\%03o', b) }.freeze

  def main(argv)
    out = nil
    entry = nil
    ir_out = nil
    embed = nil
    gems = nil
    without = []
    parser = OptionParser.new do |o|
      o.banner = 'usage: mrbbc-world-image.rb SCRIPT -o IMAGE --entry Owner#name [--ir FILE] [--embed FILE.c] ' \
                 '[--gems=GEM,...] [--without-gem=GEM] [-- ARGS...]'
      o.on('-o IMAGE') { |v| out = v }
      o.on('--entry SPEC') { |v| entry = v }
      o.on('--ir FILE') { |v| ir_out = v }
      o.on('--embed FILE') { |v| embed = v }
      o.on('--gems LIST') { |v| gems = v.split(',') }
      o.on('--without-gem GEM') { |v| without << v }
    end
    args = parser.parse(argv)
    script = args.shift
    abort parser.banner unless script && out && entry

    dump = MrbbcWorldDump
    lower = dump.lower_tool
    # (--no-fast-entry: the entry's start is seen only when the method itself is called, not its fast code)
    flags = ['--no-symtab', '--no-closed-consts', '--no-static-const', '--no-fast-entry', *dump.gem_flags(gems, without)]
    work = "#{out}.work"
    FileUtils.mkdir_p(work)
    rite = File.join(work, 'program.rite')
    ir = File.join(work, 'program.ir')
    mrbc = ENV['MRBC'] || File.join(dump::ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')
    dump.run!(mrbc, '-o', rite, script)
    text = dump.run!(lower, *flags, rite)
    File.write(ir, text)
    File.delete(out) if File.exist?(out)
    env = { 'MRBBC_WORLD_IMAGE' => File.expand_path(out), 'MRBBC_WORLD_DUMP_AT' => entry,
            'MRBBC_WORLD_IMAGE_PROGRAM' => Digest::SHA256.hexdigest(text), 'NFCAST_RB_TIER' => 'off' }
    # the program runs as it would until its entry starts: its output is its own (the image goes to the file)
    system(env, dump.nfcast_tool, ir, *args, chdir: File.dirname(File.expand_path(script)))
    status = $?.exitstatus
    FileUtils.cp(ir, ir_out) if ir_out
    FileUtils.rm_rf(work)
    if status == 3
      warn 'mrbbc-world-image: the world was refused (no image); the program can still run its boot'
      return 3
    end
    unless status&.zero? && File.file?(out)
      warn "mrbbc-world-image: no image (the run ended with status #{status.inspect}; was the entry #{entry} called?)"
      return 1
    end
    File.write(embed, c_source(File.binread(out), File.basename(script))) if embed
    0
  end
end

exit(MrbbcWorldImage.main(ARGV)) if $PROGRAM_NAME == __FILE__
