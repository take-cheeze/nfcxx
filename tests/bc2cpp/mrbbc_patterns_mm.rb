#!/usr/bin/env ruby
# Pattern matching and method_missing on the mrbbc route, compared with CRuby in all value layouts with normal and stress
# GC: a case/in with no else raises NoMatchingPatternError (MATCHERR); array patterns call deconstruct (Array, Struct) and
# hash patterns deconstruct_keys, then the internal __pat_values and __except (**rest) of mruby 4.1's codegen; a variable
# subject with several array or hash clauses (the register mrbc_rb --mruby41 keeps); and a call no method answers runs the
# receiver's method_missing (explicit receiver, self call, send, a class's singleton one, super to NoMethodError) and
# respond_to? asks respond_to_missing?. As in mruby, an array pattern's subject must answer deconstruct (CRuby tests
# respond_to? first), so the programs give each kind of pattern subjects that do.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'patterns' => <<~'RUBY',
    S = Struct.new(:k, :b)
    def arr(x)
      case x
      in [1, *rest] then "ary " + rest.size.to_s
      in [Integer => a, 2] then "pair " + a.to_s
      in [] then "empty"
      end
    end
    def hsh(x)
      case x
      in {k: Integer => v} then "hash " + v.to_s
      in {name: String => nm, **rest} then nm + " " + rest.size.to_s + rest.keys.inspect
      end
    end
    def str(x)
      case x
      in "ab" then "lit"
      in String => s then "str " + s
      in Float then "float"
      end
    end
    out = [arr([1, 2, 3]), arr([7, 2]), arr([]), arr(S.new(5, 2)), hsh({k: 5}), hsh({name: "x", age: 3}), hsh(S.new(4, 2))]
    out += [str("ab"), str("cd"), str(1.5)]
    out << (begin; str(:sym); rescue NoMatchingPatternError => e; e.class.to_s; end)
    out << (begin; arr([2]); rescue StandardError => e; e.class.to_s; end)
    out << (begin; hsh({}); rescue NoMatchingPatternError => e; e.class.superclass.to_s; end)
    case S.new(1, 2)
    in {k: 1 => one} then out << one
    end
    x = [3, 4]
    out << (x in [_, 4]) << (x in [_, 5])
    $stdout.write(out.inspect + "\n")
    0
  RUBY
  'method_missing' => <<~'RUBY',
    class Base
      def real = "real"
      def call_self = ghost(1, 2)
      def method_missing(name, *args)
        if name.to_s.start_with?("get_")
          "got " + name.to_s[4..] + args.inspect
        else
          super
        end
      end
      def respond_to_missing?(name, include_private = false) = name.to_s.start_with?("get_") || super
    end
    class Kid < Base
      private
      def method_missing(name, *args) = name == :ghost ? "ghost" + args.inspect : super
    end
    class Klass
      def self.method_missing(name, *args) = "cls:" + name.to_s + args.size.to_s
    end
    k = Kid.new
    out = [k.real, k.get_name, k.get_x(1, 2), k.send(:get_y, 3), k.call_self, Klass.anything(1, 2, 3, 4, 5, 6, 7, 8, 9)]
    out << (begin; k.other; rescue NoMethodError => e; e.class.to_s; end)
    out << k.respond_to?(:get_y) << k.respond_to?(:other) << k.respond_to?(:real)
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
Dir.mktmpdir('mrbbc-patterns-mm') do |dir|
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
puts "mrbbc patterns and method_missing: #{checks} differential checks passed"
