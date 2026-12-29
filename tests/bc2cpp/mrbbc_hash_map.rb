#!/usr/bin/env ruby
# Hash#map with a block (the block gets each [key, value] pair and the value is an Array of the results) and Bignum keys. Compiled through
# mrbbc and compared with CRuby's stdout and exit status (tests/mrbbc/hash_map).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/hash_map/program.rb')
entry = File.join(root, 'tests/mrbbc/hash_map/entry.rb')
probes = %w[joined pairs empty single bigkey]
checks = 0
Dir.mktmpdir('mrbbc-hash-map') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = probes.map do |name|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "hash-map-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      probes.each_with_index do |name, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name)
        got = [out.b, status.exitstatus]
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Hash#map: #{probes.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
