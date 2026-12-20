#!/usr/bin/env ruby
# mruby 4.1 runtime behaviour on the mrbbc route, where the pinned mruby 4.0 differs: a protected method called with an
# explicit receiver from inside its class (or a subclass, a block, a module) runs, as in CRuby; `Kernel.puts` and the other
# module functions are self calls (mrbbc_lower rewrites them); and == / eql? of a recursive Array, Hash or Struct
# terminates, a pair met again counting as equal. Each program's stdout, exit status and last stderr line are compared with
# CRuby in all value layouts, with normal and stress GC.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'defined_call' => <<~'RUBY',
    # defined?(Const.call) of a constant that is not defined is nil (CRuby), not the constant's NameError
    class K; def self.hi = 1; end
    out = [defined?(Nope), defined?(Nope.make), defined?(Nope::X.make(1)), defined?(K.hi), defined?(K.nope), defined?(Nope.make(1))]
    $stdout.write(out.inspect + "\n")
    0
  RUBY
  'regexp_delimiters' => <<~'RUBY',
    # the escaped delimiter of a %r literal keeps its backslash when it is a regexp metacharacter (CRuby's text), else loses it
    out = [%r[a\[b\]c].source, %r!a\!b!.source, %r{a\{b\}}.source, %r(a\(b\)).source, %r|a\|b|.source, %r<a\<b\>>.source,
           %r-a\-b-.source, %r[a\[b\]c].match?("a[b]c")]
    $stdout.write(out.inspect + "\n")
    0
  RUBY
  'protected' => <<~'RUBY',
    module Cmp
      protected def key = @k
      def same?(o) = o.key == key
    end
    class A
      include Cmp
      def initialize(v) = (@v = v; @k = v)
      def cmp(o) = o.v == v
      def blk(o) = [1].map { o.v }.first
      def via_send(o) = o.send(:v)
      protected def v = @v
    end
    class B < A; def peek(o) = o.v; end
    class C; def peek(o) = o.v; end
    a = A.new(1)
    out = [a.cmp(A.new(1)), B.new(2).peek(A.new(2)), a.blk(A.new(3)), a.via_send(A.new(4)), a.same?(A.new(1))]
    out << (begin; a.v; rescue NoMethodError => e; e.class.to_s; end)
    out << (begin; C.new.peek(a); rescue NoMethodError => e; e.class.to_s; end)
    out << (begin; a.public_send(:v); rescue NoMethodError => e; e.class.to_s; end)
    out << (begin; A.new(1).same?(C.new); rescue NoMethodError => e; e.class.to_s; end)
    $stdout.write(out.inspect + "\n")
    0
  RUBY
  'kernel' => <<~'RUBY',
    Kernel.puts "kp"
    Kernel.print "kpr\n"
    $stdout.write(Kernel.format("%03d", 7) + "\n")
    $stdout.write(Kernel.Integer("12").to_s + " " + Kernel.Float("1.5").to_s + "\n")
    Kernel.putc "x"
    Kernel.puts
    begin
      Kernel.raise ArgumentError, "from Kernel"
    rescue ArgumentError => e
      $stdout.write(e.message + "\n")
    end
    Kernel.exit 3
  RUBY
  'recursive' => <<~'RUBY',
    a = [1]; a << a
    b = [1]; b << b
    c = [2]; c << c
    h = {}; h[:s] = h
    g = {}; g[:s] = g
    x = [h]; y = [g]; h[:a] = x; g[:a] = y
    S = Struct.new(:v, :n)
    s = S.new(1); s.n = s
    t = S.new(1); t.n = t
    u = S.new(2); u.n = u
    p1 = [1]; p2 = [p1]; p1 << p2
    q1 = [1]; q2 = [q1]; q1 << q2
    class Boom; def ==(o) = raise("boom"); end
    out = [a == b, a.eql?(b), a == c, a == a.dup, h == g, s == t, s.eql?(t), s == u, p1 == q1, p2 == q2, p1 == q2]
    out << (begin; [[Boom.new]] == [[Boom.new]]; rescue => e; e.message; end)
    out << (a == b)
    $stdout.write(out.inspect + "\n")
    0
  RUBY
}

def normalize(err)
  return '' if err.empty?

  err.lines.last.split(': ', 2).last
end

root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-mruby41-runtime') do |dir|
  programs.each do |name, program|
    source = File.join(dir, "#{name}.rb")
    File.write(source, program)
    expected_out, expected_err, expected_status = Open3.capture3(RbConfig.ruby, source, chdir: root)
    expected_err = normalize(expected_err)
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, chdir: root)
        unless out == expected_out && normalize(err) == expected_err && status.exitstatus == expected_status.exitstatus
          raise "#{name} layout=#{value} GC=#{threshold.inspect}: stdout #{out.inspect} (want #{expected_out.inspect}), " \
                "stderr #{err.inspect} (want #{expected_err.inspect}), status #{status.exitstatus} (want #{expected_status.exitstatus})"
        end
        checks += 1
      end
    end
  end
end
puts "mrbbc mruby 4.1 runtime: #{checks} differential checks passed"
