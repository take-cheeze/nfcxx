#!/usr/bin/env ruby
# A program's subclasses of String, Hash and Array with instance variables, a keyword default that names an earlier keyword
# (CRuby's local read; the fork's parser reads a call), Module#append_features (ActiveSupport::Concern), `send` of a program
# that defines one for another class, and Module#constants (not Object's): each result must match CRuby's, through the lowering,
# for the three value layouts with normal and stress GC. The programs print what they answer (no Hash#inspect: its form
# differs between CRuby releases).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

program = <<~'RUBY'
  class Lit < String
    attr_reader :retryable

    def initialize(string, retryable: false)
      @retryable = retryable
      super(string)
    end

    def +(other)
      Lit.new(super(other.to_s), retryable: @retryable)
    end

    def [](*args)
      got = super
      got.nil? ? nil : Lit.new(got)
    end

    def to_s = self
  end

  class Inq < String
    def method_missing(name, *args)
      name.to_s.end_with?("?") ? self == name.to_s[0..-2] : super
    end

    def respond_to_missing?(name, include_all = false) = name.to_s.end_with?("?") || super
  end

  class Opts < Hash
    def initialize(parent = nil)
      @parent = parent
      if @parent.is_a?(Opts)
        super() { |_h, k| @parent[k] }
      else
        super()
        update(@parent) if @parent
      end
    end

    def parent = @parent
  end

  class Bag < Array
    def initialize(tag)
      @tag = tag
      super()
    end

    def tag = @tag
  end

  module Conc
    def self.extended(base) = base.instance_variable_set(:@deps, [])

    def append_features(base)
      return false if base < self
      super
      base.extend const_get(:ClassMethods) if const_defined?(:ClassMethods)
      base.class_eval(&@blk) if instance_variable_defined?(:@blk)
    end

    def included(base = nil, &block)
      base.nil? ? (@blk = block) : super
    end
  end

  module Acts
    extend Conc
    included { @acts = [] }
    module ClassMethods
      def act(name) = (@acts << name).size
    end
  end

  class Model
    include Acts
    act :a
    act :b
  end

  class Agent
    def send(x) = [:agent, x]
  end

  def opt(*args, x: 1, y: x, z: y + 1) = [args, x, y, z]

  a = Lit.new("id", retryable: true)
  b = Lit.new("name")
  r = []
  r << a.class.to_s << a.is_a?(String) << (String === a) << a.retryable << (a + b).class.to_s << (a + b) << (a + b).retryable
  r << a[0].class.to_s << a[0, 1] << a.to_s.equal?(a) << "#{a}!" << (a == "id") << ("id" == a) << { a => 1 }["id"]
  c = a.dup
  c << "x"
  r << c.class.to_s << c << a << c.retryable << a.upcase.class.to_s << File.join(a, "p") << format("%s-%s", a, b)
  e = Inq.new("production")
  r << e.production? << e.development? << e.respond_to?(:test?) << e.respond_to?(:upcase) << e.size
  o = Opts.new({ a: 1 })
  o2 = Opts.new(o)
  o2[:b] = 2
  r << o.parent.to_a << o2[:a] << o2[:b] << o2.parent.equal?(o) << o2.dup.parent.equal?(o) << o2.merge(c: 3).parent.equal?(o)
  g = Bag.new(:t)
  g << 1 << 2
  r << g.tag << g.size << g.dup.tag << g.class.to_s
  r << Model.act(:c) << Model.is_a?(Acts::ClassMethods) << Model.include?(Acts)
  r << Agent.new.send(1) << Model.send(:act, :d)
  r << opt(1) << opt(x: 5) << opt(x: 5, y: 7) << opt(z: 0)
  r << Class.new { const_set(:K, 1) }.constants << Model.constants.include?(:Agent)
  puts r.map(&:inspect).join("\n")
  0
RUBY
checks = 0
Dir.mktmpdir('mrbbc-string-subclass') do |dir|
  source = File.join(dir, 'program.rb')
  File.write(source, program)
  expected, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, source)
  raise "reference failed: #{err}" unless status.success?
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "string-subclass-#{value}"), return_status: true,
                                      value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      unless status.success? && out.b == expected.b
        raise "string subclass layout=#{value} GC=#{threshold.inspect}: got #{out.inspect} #{err}, CRuby #{expected.inspect}"
      end
      checks += 1
    end
  end
end
puts "string, hash and array subclasses with instance variables and the other closed-world forms: #{checks} differential checks passed (3 layouts, default/stress GC)"
