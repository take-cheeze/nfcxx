#!/usr/bin/env ruby
# Ordinary pairs use CRuby; mutation uses a recorded pinned-mruby oracle because Hash#each snapshots its pairs.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-hash-iteration') do |dir|
  %w[hash_iter hash_iter_mutation].each do |name|
    fixture = File.join(root, "tests/mrbbc/lower/#{name}.rb")
    lines = File.readlines(fixture)
    source = File.join(dir, "#{name}.rb")
    File.write(source, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect + \"\\n\")\n0\n")
    want = fixture.sub(/\.rb\z/, '.want')
    if File.file?(want)
      expected = File.binread(want)
    else
      expected, err, status = Open3.capture3(RbConfig.ruby, source)
      raise "Hash reference: #{err}" unless status.success? && err.empty?
    end
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected.b
        checks += 1
      end
    end
  end
  %w[8 4 16].each do |value|
    { 'block' => ['{}.each(&1)', 'TypeError'],
      'nil_block' => ['{}.each(&nil)', 'NotImplementedError'],
      'key_frozen' => ['{ "key" => 1 }.each { |key, value| key.setbyte(0, 88) }', 'FrozenError'],
      'receiver_frozen' => ['{ a: 1 }.freeze.each { |key, value| value = 2; }', nil],
      'memo_frozen' => ['{ a: 1 }.each_with_object([].freeze) { |pair, memo| memo << pair }', 'FrozenError'],
      'map' => ['{}.map { |pair| pair }', 'NotImplementedError'] }.each do |name, (body, error)|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n0\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      valid = error ? status.exitstatus == 1 && err.include?("(#{error})") : status.success? && err.empty?
      raise "Hash #{name}: #{out.inspect} #{err}" unless valid && out.empty?
      checks += 1
    end
    test = File.join(dir, 'no_block.rb')
    File.write(test, '{}.each' + "\n")
    env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
    out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                    '--backend=mrbbc', "--mrbbc-value=#{value}", test)
    raise "Hash no block must refuse: #{out} #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
    checks += 1
  end
end
puts "Hash iteration: #{checks} differential/error/refusal checks passed"
