#!/usr/bin/env ruby
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
root = File.expand_path('../..', __dir__)
program = <<~'RUBY_SOURCE'
  def emit_slice(value)
    if value.nil?
      $stdout.write("nil;")
    elsif value.is_a?(String)
      $stdout.write("s#{value.bytesize}:#{value};")
    else
      $stdout.write("a#{value.size}:")
      value.each { |item| $stdout.write("#{item};") }
    end
  end
  $bounds = [nil, -9, -1, 0, 1, 3, 4, 9]
  $strings = ["".b, "abcd".b, "a\0b".b, "日本語".b]
  $arrays = [[], [0, 1, 2, 3]]
  $bounds.each do |first|
    $bounds.each do |last|
      included = (first..last)
      excluded = (first...last)
      $strings.each { |value| emit_slice(value[included]); emit_slice(value[excluded]) }
      $arrays.each { |value| emit_slice(value[included]); emit_slice(value[excluded]) }
    end
  end
  0
RUBY_SOURCE
checks = 0
Dir.mktmpdir('mrbbc-range-slices') do |dir|
  source = File.join(dir, 'slices.rb')
  File.write(source, program)
  expected, err, status = Open3.capture3(RbConfig.ruby, source)
  raise "slice reference failed: #{err}" unless status.success? && err.empty?
  lines = File.readlines(File.join(root, 'tests/mrbbc/lower/range_values.rb'))
  metadata = File.join(dir, 'metadata.rb')
  File.write(metadata, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect + \"\\n\")\n0\n")
  # Literal frozen state and a fully unbounded Range's inspect differ from CRuby; recorded with the pinned mruby.
  metadata_expected = File.binread(File.join(root, 'tests/mrbbc/lower/range_values.want'))
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "slices-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      unless status.success? && err.empty? && out.b == expected.b
        index = (0...[out.bytesize, expected.bytesize].min).find { |i| out.getbyte(i) != expected.getbyte(i) } || [out.bytesize, expected.bytesize].min
        raise "slice layout=#{value} GC=#{threshold.inspect} #{status.inspect}, offset=#{index}: got #{out.byteslice(index, 80).inspect}, expected #{expected.byteslice(index, 80).inspect}; #{err}"
      end
      checks += 768 # 8 x 8 bounds, inclusive/exclusive, four byte strings and two Arrays
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [metadata], output: File.join(dir, "metadata-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "Range metadata layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == metadata_expected
      checks += 1
    end
    # Range#=== of an Integer Range with a Float, past the end, an excluded end and another class: CRuby's answers
    membership = File.join(dir, 'membership.rb')
    File.write(membership, "puts((1..3) === 1.5)\nputs((1..3) === 3.5)\nputs((1...3) === 3)\nputs((1..3) === \"x\")\n")
    want, = Open3.capture2(RbConfig.ruby, membership)
    exe = ScriptWorldMrbbcBuild.build(sources: [membership], output: File.join(dir, "membership-#{value}"), value: value)
    out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
    raise "Range membership layout=#{value}: #{out.inspect} #{err}" unless status.success? && err.empty? && out == want
    checks += 1
    # Ranges of Strings and Floats: CRuby's answers
    others = File.join(dir, 'others.rb')
    File.write(others, <<~'RUBY_SOURCE')
      puts [("a".."z"), (1.0..2.0), ("a"..."c")].inspect
      puts [("a".."c").to_a, ("a".."z").size, ("y".."ab").to_a, ("a"..."c").include?("b"), ("a".."c") === "bb"].inspect
      puts [(1.0..2.0).include?(1.5), (1.0..2.0).min, (1.0...2.0).cover?(2.0)].inspect
    RUBY_SOURCE
    want, = Open3.capture2(RbConfig.ruby, others)
    exe = ScriptWorldMrbbcBuild.build(sources: [others], output: File.join(dir, "others-#{value}"), value: value)
    out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
    raise "Range of other bounds layout=#{value}: #{out.inspect}, want #{want.inspect} #{err}" unless status.success? && err.empty? && out == want
    checks += 1
    # still refused: Range.new and a subclass of Range (NotImplementedError), and a bound past the 64-bit range (RangeError)
    { 'constructor' => 'Range.new(1, 2)', 'subclass' => 'class RangeChild < Range; end',
      'min_begin' => '"abcd"[(-9223372036854775808)..2]',
      'min_end' => '[0, 1][0..(-9223372036854775808)]' }.each do |name, body|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "Range #{name}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?(name.start_with?('min_') ? '(RangeError)' : '(NotImplementedError)')
      checks += 1
    end
  end
end
puts "Range slicing: #{checks} differential/metadata/error/refusal checks passed"
