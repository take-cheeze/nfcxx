#!/usr/bin/env ruby
# Native rescue regions, exception objects (rescue => e, e.message, re-raise), Struct.new of literal members, File.open with a
# block and io.read. Each program's stdout, exit status and last stderr line are compared with CRuby in all value layouts,
# with normal and stress GC. An ensure clause remains refused.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'rescue_basics' => <<~'RUBY',
    class E < StandardError; end

    def f(x)
      begin
        raise E, "bad" if x
        1
      rescue E => e
        e.message
      end
    end

    def g(x)
      begin
        raise "boom" if x
        2
      rescue => e
        e.message
      end
    end

    def h
      return 5
    rescue StandardError
      6
    end

    def deep(x)
      [1, 2].each { |v| raise E, "in block #{v}" if x }
      :none
    end

    def k(x)
      deep(x)
    rescue E => e
      "k:" + e.message
    end

    $stdout.write(f(false).to_s + "\n")
    $stdout.write(f(true) + "\n")
    $stdout.write(g(true) + "\n")
    $stdout.write(h.to_s + "\n")
    $stdout.write(k(true) + "\n")
    $stdout.write(k(false).to_s + "\n")
    begin
      raise E, "main"
    rescue E => e
      $stdout.write(e.message + "\n")
    end
    0
  RUBY
  'rescue_regions' => <<~'RUBY',
    class E < StandardError; end
    class F < E; end

    def loop_break(n)
      i = 0
      out = []
      while i < n
        begin
          i += 1
          raise F, "f#{i}" if i == 2
          break if i == 4
          out << i
        rescue E => e
          out << e.message
        end
      end
      out.join(",")
    end

    def nested(x)
      begin
        begin
          raise F, "inner" if x == 1
          raise E, "outer" if x == 2
          "fine"
        rescue F => e
          raise E, "re:" + e.message
        end
      rescue E => e
        "caught " + e.message
      end
    end

    def reraise(x)
      begin
        raise E, "again" if x
        "ok"
      rescue E => e
        raise e
      end
    rescue E => e2
      "outer " + e2.message
    end

    def classes(x)
      begin
        case x
        when 0 then raise F, "f"
        when 1 then raise E, "e"
        when 2 then raise RuntimeError, "r"
        else raise "plain"
        end
      rescue F, RuntimeError => e
        "fr:" + e.message
      rescue => e
        "other:" + e.message
      end
    end

    def empty_rescue(x)
      begin
        raise E, "x" if x
      rescue E
      end
      "after"
    end

    def rescue_value(x)
      v = begin
        raise E, "v" if x
        10
      rescue E
        20
      end
      v + 1
    end

    $stdout.write(loop_break(6) + "\n")
    $stdout.write(nested(1) + "\n" + nested(2) + "\n" + nested(3) + "\n")
    $stdout.write(reraise(true) + "\n" + reraise(false) + "\n")
    k = 0
    while k < 4
      $stdout.write(classes(k) + "\n")
      k += 1
    end
    $stdout.write(empty_rescue(true) + "\n")
    $stdout.write(rescue_value(true).to_s + " " + rescue_value(false).to_s + "\n")
    0
  RUBY
  'uncaught_after_rescue' => <<~'RUBY',
    class E < StandardError; end
    class G < StandardError; end
    begin
      raise G, "g"
    rescue E
      $stdout.write("no")
    end
    0
  RUBY
  'struct_and_file' => <<~'RUBY',
    Point = Struct.new(:x, :y)
    pt = Point.new(1)
    pt.y = [2]
    pt.y << 3
    $stdout.write(pt.x.to_s + " " + pt.y.to_s + "\n")
    text = File.open("tests/nfcc/response/ws.rsp", "rb") { |io| io.read }
    $stdout.write(text.length.to_s + "\n")
    begin
      Point.new(1, 2, 3)
    rescue ArgumentError => e
      $stdout.write(e.message + "\n")
    end
    0
  RUBY
}

refused = <<~'RUBY'
  begin
    raise "x"
  ensure
    $stdout.write("e")
  end
  0
RUBY

def normalize(err)
  return '' if err.empty?

  err.lines.last.split(': ', 2).last
end

checks = 0
Dir.mktmpdir('mrbbc-rescue') do |dir|
  programs.each do |name, program|
    source = File.join(dir, "#{name}.rb")
    File.write(source, program)
    expected_out, expected_err, expected_status = Open3.capture3(RbConfig.ruby, source, chdir: File.expand_path('../..', __dir__))
    expected_err = normalize(expected_err)
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, chdir: File.expand_path('../..', __dir__))
        unless out == expected_out && normalize(err) == expected_err && status.exitstatus == expected_status.exitstatus
          raise "#{name} layout=#{value} GC=#{threshold.inspect}: stdout #{out.inspect} (want #{expected_out.inspect}), " \
                "stderr #{err.inspect} (want #{expected_err.inspect}), status #{status.exitstatus} (want #{expected_status.exitstatus})"
        end
        checks += 1
      end
    end
  end
  source = File.join(dir, 'refused.rb')
  File.write(source, refused)
  refusal = begin
    ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, 'refused'), return_status: true)
    nil
  rescue SystemExit
    :refused
  end
  raise 'an ensure clause must stay refused' unless refusal == :refused
  checks += 1
end
puts "mrbbc rescue, Struct and File.open: #{checks} differential checks passed"
