#!/usr/bin/env ruby
# CRuby 3.4's implicit block parameter `it` on the mrbbc route: bc2cpp's mrbbc backend compiles with the emitter's it_param
# option (bc2cpp/tools/mrbc_rb, MrbcRb.it_param), so an `it` block is the block `{ _1 }` rather than the fork's call of a
# method `it`. Each program's stdout, exit status and last stderr line are compared with CRuby in all value layouts, with
# normal and stress GC: a map, nested blocks (the inner `it` is the inner block's), a local variable named it (which wins
# over the parameter, in the block or an enclosing scope), a method named it (which does not, unless called with self.),
# several yielded values (it is the first), an Array yielded alone (not splatted), and lambdas (one required parameter:
# strict about the count; Proc#arity is not lowered yet, it_param_test.rb checks the ENTER).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'map' => <<~'RUBY',
    $stdout.write([1, 2, 3].map { it * 2 }.join(",") + "\n")
    $stdout.write(["a", "b"].map { it + it }.join(",") + "\n")
    total = 0
    [4, 5].each { total += it }
    $stdout.write(total.to_s + "\n")
    $stdout.write([3, 1, 2].select { it > 1 }.join(",") + "\n")
    0
  RUBY
  'nested' => <<~'RUBY',
    out = [1, 2].map { [10, 20].map { it + 1 }.join("/") + ":" + it.to_s }
    $stdout.write(out.join(" ") + "\n")
    pairs = [1, 2].map { x = it; [3].map { x * it } }
    $stdout.write(pairs.flatten.join(",") + "\n")
    0
  RUBY
  'locals' => <<~'RUBY',
    def it
      :method
    end

    class Box
      def it
        "box"
      end

      def plain
        [1].map { it.to_s }.join
      end

      def explicit
        [1].map { self.it }.join
      end
    end

    $stdout.write([7].map { it * 3 }.join + "\n") # the parameter, not the method it
    $stdout.write(Box.new.plain + " " + Box.new.explicit + "\n")
    $stdout.write([5].map { it = 9; it }.join + "\n") # a local variable it in the block
    $stdout.write([5].map { it = 9 if false; it.inspect }.join + "\n")
    it = 4
    $stdout.write([1, 2].map { it + 1 }.join(",") + "\n") # the enclosing scope's local
    0
  RUBY
  'yields' => <<~'RUBY',
    def two
      yield 1, 2
    end

    def one_array
      yield [3, 4]
    end

    $stdout.write(two { it }.to_s + "\n") # the first value
    $stdout.write(one_array { it.size }.to_s + "\n") # an Array alone is not splatted
    seen = []
    ["a", "b"].each_with_index { seen << it }
    $stdout.write(seen.join(",") + "\n")
    pairs = []
    { "k" => 1 }.each_with_index { pairs << it } # the first value is the pair
    $stdout.write(pairs.inspect + "\n")
    0
  RUBY
  'lambdas' => <<~'RUBY',
    double = -> { it * 2 }
    $stdout.write(double.call(21).to_s + "\n")
    begin
      double.call(1, 2)
    rescue ArgumentError
      $stdout.write("strict\n")
    end
    $stdout.write(-> { -> { it + 1 }.call(it) }.call(5).to_s + "\n") # the inner lambda's own it
    $stdout.write(lambda { it.to_s }.call(8) + "\n")
    0
  RUBY
  'uncaught' => <<~'RUBY'
    v = nil
    [1].each { v = it }
    raise "it was #{v}"
    0
  RUBY
}

def normalize(err)
  return '' if err.empty?

  err.lines.last.split(': ', 2).last
end

root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-it-param') do |dir|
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
puts "mrbbc it block parameter: #{checks} differential checks passed"
