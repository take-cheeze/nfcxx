#!/usr/bin/env ruby
# frozen_string_literal: true

# scripts/pathb-qbe-emit.rb --stream (one function at a time, for an IR too large to hold) writes the bytes --no-prune does.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_qbe_stream.rb
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
emit = File.join(root, 'scripts/pathb-qbe-emit.rb')
sources = [File.join(root, 'tests/mrbbc/runtime/closed_world_prelude.rb'), File.join(root, 'tests/mrbbc/stringio/program.rb')]

Dir.mktmpdir('mrbbc-qbe-stream') do |dir|
  ir = File.join(dir, 'program.ir')
  File.binwrite(ir, ScriptWorldMrbbcBuild.lower_ir(sources: sources, dir: dir))
  whole, stream = %w[--no-prune --stream].map do |flag|
    out, err, st = Open3.capture3(RbConfig.ruby, emit, flag, ir, binmode: true)
    raise "#{flag}: #{err}" unless st.success?

    out
  end
  raise "--stream differs from --no-prune (#{stream.bytesize} and #{whole.bytesize} bytes)" unless stream == whole
end
puts 'pathb-qbe-emit --stream: the same bytes as --no-prune'
