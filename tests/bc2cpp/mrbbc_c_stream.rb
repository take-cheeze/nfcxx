#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/pathb-c-emit.rb --stream (one function at a time, for an IR too large to hold; every data item is written, so
# the C differs) builds a program that prints what the whole-module C does, and so does scripts/pathb-c-split.rb (the same
# functions in many files), from the default lowering and from --compact's.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_c_stream.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

B = ScriptWorldMrbbcBuild
emit = File.join(B::ROOT, 'scripts/pathb-c-emit.rb')
runtime = File.join(B::ROOT, 'tests/mrbbc/runtime')
sources = [File.join(runtime, 'closed_world_prelude.rb'), File.join(B::ROOT, 'tests/mrbbc/stringio/program.rb')]
uv = MrbbcRuntimeCache.host_libraries(B.method(:capture))
onig_inc, onig_lib = B.capture(File.join(runtime, 'naraku.sh')).lines.map(&:chomp)
cflags = ['-std=c99', '-O0', '-DMRBBC_VALUE=8', '-DMRBBC_LIBUV=1', "-I#{runtime}", "-I#{onig_inc}", *uv.grep(/\A-I/)]
cc = ENV.fetch('CC', 'cc')

Dir.mktmpdir('mrbbc-c-stream') do |dir|
  ir = File.join(dir, 'program.ir')
  File.binwrite(ir, B.lower_ir(sources: sources, dir: dir, value: '8'))
  objects = [*MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: []), *MrbbcRuntimeCache.host_objects(cc, cflags)]
  whole, stream = [[], ['--stream']].map.with_index do |flags, i|
    c = File.join(dir, "program#{i}.c")
    out, err, st = Open3.capture3(RbConfig.ruby, emit, *flags, ir, binmode: true)
    raise "#{flags}: #{err}" unless st.success?

    File.binwrite(c, out)
    exe = File.join(dir, "program#{i}")
    B.capture(cc, *cflags, c, *objects, File.join(runtime, 'uv_driver.c'), onig_lib, *uv, '-lm', '-o', exe)
    Open3.capture3(exe).then { |o, e, s| [o, e, s.exitstatus] }
  end
  raise "the program did not run: #{whole.inspect}" unless whole[2] == 0 && !whole[0].empty?
  raise "--stream prints otherwise: #{stream.inspect} and #{whole.inspect}" unless stream == whole

  compact = File.join(dir, 'compact.ir')
  File.binwrite(compact, B.lower_ir(sources: sources, dir: dir, value: '8', flags: ['--mrbbc-compact']))
  raise '--compact did not shrink the IR' unless File.size(compact) < File.size(ir)
  raise '--compact lowers no send as one call' unless File.binread(compact).include?('mrbbc_send_ic')

  # (small files, and the largest functions in files of their own; the smaller ones have the shared data in several files too)
  { 'default' => [ir, 200_000, false], 'compact' => [compact, 20_000, true] }.each do |name, (file, bytes, many_data)|
    out_dir = File.join(dir, "split-#{name}")
    B.capture(RbConfig.ruby, File.join(B::ROOT, 'scripts/pathb-c-split.rb'), "--chunk-bytes=#{bytes}", '--big-bytes=40000',
              "--cc=#{[cc, *cflags].join(' ')}", file, out_dir)
    files = Dir.children(out_dir).grep(/\.c\z/)
    data = many_data ? files.grep(/\Adata_/).length > 1 : files.include?('data.c')
    raise "one file only: #{files}" unless files.grep(/\Ac_/).length > 1 && files.grep(/\Abig_/).any? && data

    exe = File.join(dir, "split-#{name}.exe")
    B.capture(cc, *cflags, "@#{File.join(out_dir, 'objects.txt')}", *objects, File.join(runtime, 'uv_driver.c'), onig_lib,
              *uv, '-lm', '-o', exe)
    split = Open3.capture3(exe).then { |o, e, s| [o, e, s.exitstatus] }
    raise "the split C (#{name}) prints otherwise: #{split.inspect} and #{whole.inspect}" unless split == whole
  end

  # A function more in the middle of the program leaves the other files as they were (a compiler cache compiles only what changed).
  text = File.binread(ir)
  at = text.index("\n(function ", text.bytesize / 2) + 1
  File.binwrite(more = File.join(dir, 'more.ir'), text.byteslice(0, at) + %[(function "mrbbc_added" (ret void) (params)\n  (return))\n] + text.byteslice(at..))
  sets = [ir, more].each_with_index.map do |file, i|
    out_dir = File.join(dir, "stable#{i}")
    B.capture(RbConfig.ruby, File.join(B::ROOT, 'scripts/pathb-c-split.rb'), '--chunk-bytes=50000', file, out_dir)
    Dir.children(out_dir).grep(/\Ac_.*\.c\z/).to_h { |f| [f, File.binread(File.join(out_dir, f))] }
  end
  changed = sets[1].count { |f, body| sets[0][f] != body }
  raise "a function more changed #{changed} of #{sets[1].length} files" unless sets[0].length > 8 && changed <= 2
end
puts 'pathb-c-emit --stream and pathb-c-split: the program prints what the whole-module C does'
