#!/usr/bin/env ruby
# frozen_string_literal: true

# Assembles a single runnable mruby script from the 3rd/optcarrot submodule
# (real, unpatched upstream source -- see README.md) plus this directory's
# shims.rb and runner_tail.rb. Not committed to the repo since it's fully
# mechanical to regenerate.
#
# mruby has no `require`/`load`, so optcarrot's own require_relative-based
# file layout can't be used as-is: this walks the exact same 9 files in the
# exact same order optcarrot.rb's own require_relative list loads them in
# (nes.rb first -- it defines constants cpu.rb's own class body reads at
# load time -- then opt.rb before cpu.rb/ppu.rb, which each require_relative
# it themselves), stripping every require_relative line since the
# concatenation IS the loading.
#
# Running the bundle also needs 3rd/mruby patched with
# the pinned fork commit (mruby-module-function-scope) (applied here, idempotent) --
# without it, optcarrot's own driver.rb/palette.rb/driver/misc.rb (bare
# `module_function`) fail to load with a NoMethodError vendored mruby never
# implemented that scope form for. See that patch's own preamble, and
# ../../cmake/build-mruby.cmake, which applies it to the project's real
# mruby build the same way.
#
# Set OPTCARROT_NO_SHIMS=1 to make a CRuby bundle using upstream APIs directly.
# Set OPTCARROT_NATIVE=1 for the bundle of the native route (mrbbc, tests/bc2cpp/run_optcarrot.sh with
# SCRIPT_WORLD_BACKEND=mrbbc): a closed program, so it has no shims (the mruby interpreter's gaps they fill are not
# mrbbc's: its runtime has File.binread, Process.clock_gettime, Hash#compare_by_identity and String#sum) and it inlines
# the mappers lib/optcarrot/rom.rb requires (mapper/*.rb, in rom.rb's order, after rom.rb: each reopens module
# Optcarrot and subclasses ROM). The VM bundle keeps leaving them out (its runs use NROM ROMs only). Every
# require_relative line is stripped as before; the two `require` calls left (zlib for a .zip ROM, stackprof) are
# lowered by mrbbc to a no-op that gives false (docs/notes/mrbbc-pathb.md, "Optcarrot's native route").
# Usage: build_bundle.rb OUT_FILE

removed_optimizations = %w[OPTCARROT_STATIC_DISPATCH OPTCARROT_STATIC_PPU
                           OPTCARROT_IR_LUT BC2CPP_IR_CPU_DISPATCH]
requested = removed_optimizations.select { |name| ENV[name] == '1' }
abort "Removed workload-specific optimization: #{requested.join(', ')}; use general IR inlining" unless requested.empty?

require_relative '../bc2cpp/world_root'
require 'fileutils'
require 'open3'

ROOT = BC2CPP_WORLD_ROOT
PROBE_DIR = __dir__
OPTCARROT_DIR = File.join(ROOT, '3rd/optcarrot')
MRUBY_DIR = File.join(ROOT, '3rd/mruby')

out_file = ARGV[0] or abort "usage: #{$PROGRAM_NAME} OUT_FILE"

unless Dir.exist?(File.join(OPTCARROT_DIR, 'lib'))
  abort "#{OPTCARROT_DIR} is empty -- run `git submodule update --init 3rd/optcarrot` first"
end

unless Dir.exist?(File.join(MRUBY_DIR, 'include'))
  abort "#{MRUBY_DIR} is empty -- run `git submodule update --init 3rd/mruby` first"
end


# Real require_relative order from 3rd/optcarrot/lib/optcarrot.rb, with
# opt.rb spliced in where cpu.rb's and ppu.rb's own require_relative "opt"
# put it (both need CodeOptimizationHelper defined before their own class
# bodies reference it, even though only the --opt path actually calls it).
LIB = File.join(OPTCARROT_DIR, 'lib')
FILES = %w[
  optcarrot.rb
  optcarrot/nes.rb
  optcarrot/rom.rb
  optcarrot/pad.rb
  optcarrot/opt.rb
  optcarrot/cpu.rb
  optcarrot/apu.rb
  optcarrot/ppu.rb
  optcarrot/palette.rb
  optcarrot/driver.rb
  optcarrot/config.rb
].map { |f| File.join(LIB, f) }
native = ENV['OPTCARROT_NATIVE'] == '1'
if native
  rom = FILES.index(File.join(LIB, 'optcarrot/rom.rb'))
  mappers = %w[mmc1 uxrom cnrom mmc3].map { |m| File.join(LIB, "optcarrot/mapper/#{m}.rb") }
  FILES.insert(rom + 1, *mappers)
end

File.open(out_file, 'w') do |out|
  unless ENV['OPTCARROT_NO_SHIMS'] == '1' || native
    out.write(File.read(File.join(PROBE_DIR, 'shims.rb')))
    out.write(File.read(File.join(PROBE_DIR, 'shim_integer_aref.rb')))
  end
  FILES.each do |f|
    source = File.read(f)
    source.each_line do |line|
      next if line =~ /^\s*require_relative\b/

      out.write(line)
    end
    out.write("\n")
  end

  out.write(File.read(File.join(PROBE_DIR, 'runner_tail.rb')))
end

warn "wrote #{out_file}"
