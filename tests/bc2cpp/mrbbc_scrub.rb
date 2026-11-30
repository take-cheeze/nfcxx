#!/usr/bin/env ruby
# UTF-8 scrub uses CRuby as its oracle; the pinned mruby build has no String#scrub.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = <<~'RUBY_SOURCE'
  mode = ARGV[0]
  i = 1
  while i < ARGV.size
    input = ARGV[i].freeze
    output = if mode == "default"
      input.scrub
    elsif mode == "nil"
      input.scrub(nil)
    else
      input.scrub(mode)
    end
    $stdout.write("#{output.bytesize}:#{output};")
    $stdout.write(input.equal?(output) || output.frozen? ? "bad-copy" : "copy")
    i += 1
  end
  0
RUBY_SOURCE
# argv cannot contain NUL. A separate literal program below checks NUL and other boundary/dispatch cases.
inputs = ['', 'ASCII', '日本語', '😀', "\xe2\x82", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe1\x80A"]
inputs.concat((1..255).map { |byte| [byte].pack('C') })
random = Random.new(18_890)
1000.times { inputs << Array.new(random.rand(1..10)) { random.rand(1..255) }.pack('C*') }
# Cross every lead byte with second-byte boundary values and a continuation/non-continuation tail.
[0xc0, 0xc1, 0xc2, 0xdf, 0xe0, 0xed, 0xef, 0xf0, 0xf4, 0xf5, 0xff].each do |lead|
  [0x7f, 0x80, 0x8f, 0x90, 0x9f, 0xa0, 0xbf, 0xc0].each do |second|
    inputs << [lead, second, 0x80, 0x80].pack('C*')
    inputs << [lead, second, 0x41].pack('C*')
  end
end
checks = 0
errors = 0
Dir.mktmpdir('mrbbc-scrub') do |dir|
  source = File.join(dir, 'scrub.rb')
  File.write(source, program)
  modes = ['default', 'nil', '', '?', '置換']
  expected = modes.to_h do |mode|
    out, err, status = Open3.capture3(RbConfig.ruby, source, mode, *inputs)
    raise "scrub reference failed: #{err}" unless status.success? && err.empty?
    raise 'scrub reference returned an alias/frozen copy' if out.include?('bad-copy')
    [mode, out.b]
  end
  literal = File.join(dir, 'literal.rb')
  File.write(literal, <<~'RUBY_SOURCE')
    class CustomScrub
      def scrub(value)
        "custom:" + value
      end
    end
    original = "\xff\0ok"
    values = [original.scrub(""), original == "\xff\0ok", "valid".scrub(1), "valid".scrub("\xff"), "\xff".__send__(:scrub, "?"), CustomScrub.new.scrub("x")]
    values.each do |value|
      text = value.to_s
      $stdout.write("#{text.bytesize}:#{text};")
    end
    0
  RUBY_SOURCE
  literal_expected, err, status = Open3.capture3(RbConfig.ruby, literal)
  raise "literal reference failed: #{err}" unless status.success? && err.empty?
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "scrub-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      modes.each do |mode|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, mode, *inputs)
        raise "scrub mode=#{mode.inspect} layout=#{value} GC=#{threshold.inspect}: #{err}" unless status.success? && err.empty? && out.b == expected.fetch(mode)
        checks += inputs.size
      end
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [literal], output: File.join(dir, "literal-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "scrub literals layout=#{value}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == literal_expected.b
      checks += 1
    end
    {
      'type' => ['"\xff".scrub(1)', 'TypeError'],
      'replacement' => ['"\xff".scrub("\xff")', 'ArgumentError'],
      'receiver' => ['1.scrub("")', 'NoMethodError'],
      'coercion' => ["class Replacement\n  def to_str\n    \"?\"\n  end\nend\n\"\\xff\".scrub(Replacement.new)", 'NotImplementedError']
    }.each do |name, (body, error)|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "scrub #{name}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error})")
      errors += 1
    end
    { 'arity' => '"x".scrub("", "")', 'block' => '"x".scrub { "" }', 'bang' => '"x".scrub!' }.each do |name, body|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n")
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      '--backend=mrbbc', "--mrbbc-value=#{value}", test)
      raise "scrub #{name} must refuse: #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      errors += 1
    end
  end
end
puts "UTF-8 scrub: #{checks} differential checks, #{errors} error/refusal checks passed"
