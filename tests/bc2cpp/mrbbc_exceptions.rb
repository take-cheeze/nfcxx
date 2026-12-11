#!/usr/bin/env ruby
# Uncaught native class raises, raised exception objects, classes with their own initialize, and unsupported hooks. Rescue and
# rescued exception objects are in mrbbc_rescue.rb.
require 'open3'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
checks = 0
cases = {
  'standard' => ['raise StandardError, "bad"', 'bad (StandardError)'],
  'base' => ['raise Exception, "base"', 'base (Exception)'],
  'runtime' => ['fail RuntimeError, "runtime"', 'runtime (RuntimeError)'],
  'custom' => ['class E < StandardError; end; raise E, "custom"', 'custom (E)'],
  'inherited' => ['class E < StandardError; end; class F < E; end; raise F, "deep"', 'deep (F)'],
  'nested' => ['module Errors; class E < StandardError; end; end; raise Errors::E, "nested"', 'nested (Errors::E)'],
  'default' => ['class E < StandardError; end; raise E', 'E (E)'],
  'nil' => ['class E < StandardError; end; raise E, nil', 'E (E)'],
  'empty' => ['class E < StandardError; end; raise E, ""', 'E'],
  'initialize_hook' => ['class E < StandardError; def initialize(x); end; end; raise E, "x"', 'E (E)'],
  'inherited_hook' => ['class E < StandardError; def initialize(x); end; end; class F < E; end; raise F, "x"', 'F (F)'],
  'exception_hook' => ['class E < StandardError; def self.exception(x); nil; end; end; raise E, "x"', '(NotImplementedError)'],
  'format_hook' => ['class E < StandardError; def to_s; "custom"; end; end; raise E', '(NotImplementedError)'],
  'object' => ['raise StandardError.new("constructed")', 'constructed (StandardError)'],
  'nonstring' => ['raise StandardError, 123', '(NotImplementedError)']
}
Dir.mktmpdir('mrbbc-exceptions') do |dir|
  %w[8 4 16].each do |value|
    cases.each do |name, (body, expected)|
      source = File.join(dir, "#{name}.rb")
      File.write(source, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.end_with?(expected + "\n")
        checks += 1
      end
    end
  end
end
puts "Uncaught exceptions: #{checks} error/refusal checks passed"
