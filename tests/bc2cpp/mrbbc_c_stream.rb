#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/pathb-c-emit.rb --stream (one function at a time, for an IR too large to hold; every data item is written, so
# the C differs) builds a program that prints what the whole-module C does.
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
end
puts 'pathb-c-emit --stream: the program prints what the whole-module C does'
