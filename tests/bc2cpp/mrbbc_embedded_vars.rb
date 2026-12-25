#!/usr/bin/env ruby
# Brace-less interpolation (`"#@ivar"`, `"#@@cvar"`, `"#$gvar"`, as CRuby and mruby 4.1 read them) on the mrbbc route:
# bc2cpp's mrbbc backend compiles with the emitter's embedded_vars option (bc2cpp/tools/mrbc_rb, MrbcRb.embedded_vars), so
# each is the `#{...}` interpolation of the variable rather than the fork's plain text. Each program's stdout, exit status
# and last stderr line are compared with CRuby in all value layouts, with normal and stress GC: strings, symbols, %W
# words and heredocs, an unset instance variable (empty), an escaped `\#@` and single quotes (plain text). Also string
# literals too long for one bytecode constant, which the same option compiles.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'strings' => <<~'RUBY',
    class Point
      @@unit = "cm"

      def initialize(x, y)
        @x = x
        @y = y
      end

      def to_s = "(#@x, #@y)"
      def missing = "[#@nothing]"
      def self.unit = "unit #@@unit" # mrbbc lowers a class variable of a class method, not yet of an instance method
    end

    $name = "pt"
    p1 = Point.new(1, 2)
    $stdout.write("#$name #{p1} #$name\n")
    $stdout.write(p1.missing + "\n")
    $stdout.write(Point.unit + "\n")
    $stdout.write("#$name-#{1 + 1}-#$name\n")
    0
  RUBY
  'literals' => <<~'RUBY',
    @v = "w"
    $g = "G"
    $stdout.write(:"s#@v".inspect + "\n")
    $stdout.write(%W[a#@v b #$g].join(",") + "\n")
    text = <<~EOS
      one #@v
        two #$g
    EOS
    $stdout.write(text)
    0
  RUBY
  'plain' => <<~'RUBY',
    @v = "w"
    $stdout.write("\#@v" + '#@v' + "#@" + "#$ " + "\n")
    $stdout.write(%w[#@v].join + "\n")
    0
  RUBY
  # literals of more bytes than a bytecode constant's 16-bit length holds
  'long_literals' => <<~RUBY,
    # frozen_string_literal: true
    text = "#{'abcdefg' * 10_000}"
    table = { "#{'xy' * 35_000}" => 7 }
    lines = <<~EOS
      #{(0...4000).map { |i| "line #{i} of the text" }.join("\n  ")}
    EOS
    mixed = "#{'xy' * 33_000}\#{table.size}!"
    $stdout.write([text.bytesize, text.byteslice(65_530, 12), table["xy" * 35_000], lines.lines.size, lines.bytesize, mixed.bytesize, mixed[-4, 4]].inspect + "\\n")
    0
  RUBY
}

def normalize(err)
  return '' if err.empty?

  err.lines.last.split(': ', 2).last
end

root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-embedded-vars') do |dir|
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
puts "mrbbc brace-less interpolation: #{checks} differential checks passed"
