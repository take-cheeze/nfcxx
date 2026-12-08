#!/usr/bin/env ruby
# A bare `nil?` as an if/unless condition on the mrbbc route: it is self.nil?, as in CRuby and mruby 4.1 (#6874); the
# 4.0-based fork's codegen tests nil instead, so the condition was always true. bc2cpp's mrbbc backend compiles with the
# emitter's mruby41 option (bc2cpp/tools/mrbc_rb, MrbcRb.options[:mruby41]). Each program's stdout, exit status and last
# stderr line are compared with CRuby in all value layouts, with normal and stress GC.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

programs = {
  'nil_p' => <<~'RUBY',
    class Probe
      def if_form
        if nil?
          "nil"
        else
          "obj"
        end
      end

      def unless_form
        reached = false
        unless nil?
          reached = true
        end
        reached
      end

      def ternary = (nil? ? 1 : 2)
      def modifier = (:set unless nil?)
    end

    class NilClass
      def probe = (nil? ? "nil" : "obj")
    end

    p1 = Probe.new
    $stdout.write([p1.if_form, p1.unless_form.to_s, p1.ternary.to_s, p1.modifier.to_s, nil.probe].join(",") + "\n")
    x = nil
    $stdout.write((x.nil? ? "a" : "b") + (nil.nil? ? "c" : "d") + "\n")
    0
  RUBY
}

def normalize(err)
  return '' if err.empty?

  err.lines.last.split(': ', 2).last
end

root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-nil-p') do |dir|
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
puts "mrbbc bare nil? condition: #{checks} differential checks passed"
