#!/usr/bin/env ruby
# Main-program rescue, exception objects (rescue => e, e.message, re-raise), Struct.new of literal members, File.open with a
# block and io.read, and break, next and return out of an ensure body in a loop (ensure_jumps). Each program's stdout, exit
# status and last stderr line are compared with CRuby in all value layouts, with normal and stress GC. A top-level ensure
# with a raise remains refused.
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
  'ensure_jumps' => <<~'RUBY',
    $log = []
    def brk(n)
      i = 0
      while true
        i += 1
        begin
          break if i == n
          $log << i
        ensure
          $log << "e#{i}"
        end
      end
      "after #{i}"
    end

    def nxt(n)
      out = []
      i = 0
      while i < 4
        i += 1
        begin
          next if i == n
          out << i
        ensure
          out << "e#{i}"
        end
        out << "t#{i}"
      end
      out.join(",")
    end

    def brk_ret(n)
      i = 0
      while true
        i += 1
        begin
          return "ret#{i}" if i == n
          break if i > 5
        ensure
          $log << "r#{i}"
        end
      end
      "exit#{i}"
    end

    def ret_loop(n)
      i = 0
      while i < 3
        i += 1
        begin
          return "r#{i}" if i == n
        ensure
          $log << i
        end
      end
      "none"
    end

    $stdout.write(brk(2) + "\n")
    $stdout.write(brk(1) + "\n")
    $stdout.write(nxt(2) + "\n")
    $stdout.write(nxt(9) + "\n")
    $stdout.write(brk_ret(2) + " " + brk_ret(9) + "\n")
    $stdout.write(ret_loop(2) + " " + ret_loop(9) + "\n")
    $stdout.write($log.join(",") + "\n")
    $log = []
    def ret_rescue_loop(n)
      i = 0
      while i < 3
        i += 1
        begin
          begin
            raise "x" if i == 1
            return "r#{i}" if i == n
          rescue => e
            $log << "resc"
          end
        ensure
          $log << i
        end
      end
      "none"
    end
    $stdout.write(ret_rescue_loop(2) + " " + ret_rescue_loop(9) + "\n")
    $stdout.write($log.join(",") + "\n")
    j = 0
    while true
      j += 1
      begin
        break if j == 2
        $stdout.write("m#{j}\n")
      ensure
        $stdout.write("mE#{j}\n")
      end
    end
    $stdout.write("main #{j}\n")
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
