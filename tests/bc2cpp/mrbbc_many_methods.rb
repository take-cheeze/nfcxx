# frozen_string_literal: true
# A program of more than 16383 methods (the Discourse world has far more): the numbers of the later ones do not fit a def table's
# row, so their defs take other lowering paths. Generated: filler methods, then the shapes that no small test gives such a number.
#   ruby tests/bc2cpp/mrbbc_many_methods.rb
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

filler = (0...17).map do |k|
  "class Filler#{k}\n#{(0...1000).map { |i| "  def f#{k}_#{i} = #{i}\n" }.join}end\n"
end.join
TAIL = <<~'RUBY'
  module Dsl
    def with(value) = (yield if value < 3)
    def included(base = nil, &block)
      return @block = block if base.nil?
      base.class_eval(&@block)
    end
  end
  class Table < Hash
    extend Dsl
    with(1) do
      def slice(*keys) = [:table, *super(*keys)]
      def only_here = 1
      def self.made = :made
    end
  end
  module Part
    extend Dsl
    included { def from_part = :part }
  end
  class Whole
    include Part
    def last(a, k: 0) = [a, k]
    class << self
      def built = new
    end
  end
  p Table.new.slice(:a), Table.instance_method(:only_here).owner, Table.made
  p Object.private_method_defined?(:only_here), Object.method_defined?(:only_here), Object.method_defined?(:from_part)
  begin
    3.only_here
  rescue NoMethodError
    p :none
  end
  p({ a: 1, b: 2 }.slice(:a), Whole.built.from_part, Whole.new.last(1, k: 2), Filler16.new.f16_999, Filler0.new.send(:f0_7))
RUBY

Dir.mktmpdir('mrbbc-many') do |dir|
  program = File.join(dir, 'many.rb')
  File.write(program, filler + TAIL)
  expected, err, st = Open3.capture3(RbConfig.ruby, '--disable-gems', program)
  raise "reference: #{err}" unless st.success?

  # (through the C in several files: QBE needs more memory than a CI machine has for the dispatch of so many methods)
  build = ScriptWorldMrbbcBuild
  runtime = File.join(build::ROOT, 'tests/mrbbc/runtime')
  uv = MrbbcRuntimeCache.host_libraries(build.method(:capture))
  onig_inc, onig_lib = build.capture(File.join(runtime, 'naraku.sh')).lines.map(&:chomp)
  cflags = ['-std=c99', '-O2', '-DMRBBC_VALUE=8', '-DMRBBC_LIBUV=1', "-I#{onig_inc}", *uv.grep(/\A-I/)]
  File.binwrite(ir = File.join(dir, 'many.ir'), build.lower_ir(sources: [File.join(runtime, 'closed_world_prelude.rb'), program], dir: dir, value: '8'))
  FileUtils.mkdir_p(split = File.join(dir, 'split'))
  build.capture(RbConfig.ruby, File.join(build::ROOT, 'scripts/pathb-c-split.rb'), "--cc=cc -std=gnu99 -O0 -w -DMRBBC_VALUE=8 -I#{runtime}", ir, split)
  exe = File.join(dir, 'many')
  build.capture('cc', *cflags, "@#{split}/objects.txt", *MrbbcRuntimeCache.runtime_objects('cc', cflags, removed: []),
                *MrbbcRuntimeCache.host_objects('cc', cflags), File.join(runtime, 'uv_driver.c'), onig_lib, *uv, '-lm', '-o', exe)
  out, err, st = Open3.capture3(exe)
  raise "#{out}#{err}\nwant:\n#{expected}" unless st.success? && err.empty? && out == expected
end
puts 'more than 16383 methods: 1 check passed'
