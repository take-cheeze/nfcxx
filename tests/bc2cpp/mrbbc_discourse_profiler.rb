#!/usr/bin/env ruby
# Production-mode coverage of Discourse's lib/method_profiler.rb: the pinned file (tests/mrbbc/discourse/upstream, checked
# against manifest.json) with worlds/discourse/overlay/0001 applied by patch, as a production build has it, compiled whole
# through mrbbc. Its request path (start, stop, transfer, clear, the instrumentation guard the overlay turns off, the
# callback registry) runs Thread.current's fiber-locals, Process.clock_gettime and GC.stat; the native output and exit status
# are compared with CRuby on the same patched file, in three value layouts with default and stress GC.
# The file's String class_eval (the SQL/Redis/HTTP patches a production build never installs) compiles to a run-time
# NotImplementedError (the program stops with it), checked natively; the debugging-only SQL logger reaches Rails, a NameError in both.
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
upstream = File.join(root, 'tests/mrbbc/discourse/upstream')
pristine = File.join(upstream, 'method_profiler.rb')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse pin changed' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
raise 'method_profiler snapshot changed' unless
  Digest::SHA256.file(pristine).hexdigest == manifest.fetch('files').fetch('method_profiler.rb')
patch = File.join(root, 'worlds/discourse/overlay/0001-method-profiler-off.patch')
entry = File.join(root, 'tests/mrbbc/discourse/production/profiler_entry.rb')

checks = 0
Dir.mktmpdir('mrbbc-discourse-profiler') do |dir|
  patched_dir = File.join(dir, 'patched')
  FileUtils.mkdir_p(File.join(patched_dir, 'lib'))
  File.write(File.join(patched_dir, 'lib/method_profiler.rb'), File.read(pristine))
  abort 'overlay 0001 does not apply to the pinned file' unless system('patch', '-p1', '-F0', '-s', '-d', patched_dir, in: patch)
  production = File.read(File.join(patched_dir, 'lib/method_profiler.rb'))
  raise 'overlay 0001 left the instrumentation on' if production.include?('MethodProfiler.patch(Redis::Client')

  program = File.join(dir, 'profiler.rb')
  File.write(program, "#{production}\n#{File.read(entry)}")
  expected, err, status = Open3.capture3(RbConfig.ruby, program)
  raise "CRuby reference failed: #{err}" unless status.success? && err.empty?
  raise 'CRuby reference printed too little' unless expected.lines.size >= 20

  # The eval the closed world cannot run: a String class_eval is a run-time NotImplementedError (CRuby compiles it). The
  # runtime's NotImplementedError is never rescued (it has no class object), so the program stops with it.
  eval_program = File.join(dir, 'eval.rb')
  File.write(eval_program, "#{production}\nclass Probe; def go; end; end\nputs 'before'\n" \
                           "MethodProfiler.patch(Probe, [:go], :sql)\nputs 'patched'\n0\n")

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "profiler-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "profiler layout=#{value} GC=#{threshold.inspect}: status #{status.exitstatus} #{err}\n#{out}" unless
        status.success? && err.empty?
      raise "profiler layout=#{value} GC=#{threshold.inspect} differs from CRuby:\n#{out}\n--- CRuby\n#{expected}" unless
        out == expected
      checks += 1
    end
    eval_exe = ScriptWorldMrbbcBuild.build(sources: [eval_program], output: File.join(dir, "eval-#{value}"),
                                           return_status: true, value: value)
    out, err, status = Open3.capture3(eval_exe)
    want = "#{eval_exe}: class_eval of a String is not supported: a closed world has no eval (NotImplementedError)\n"
    raise "eval layout=#{value}: #{status.exitstatus} #{out.inspect} #{err.inspect}" unless
      status.exitstatus == 1 && out == "before\n" && err == want
    checks += 1
  end
end
puts "Discourse production method profiler: #{checks} checks passed (overlay 0001 applied, the whole file compiled, " \
     '3 layouts, default/stress GC)'
