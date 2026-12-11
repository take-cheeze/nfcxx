# frozen_string_literal: true
# A native mrbbc world for a script that changes files: each case runs twice, the Ruby script and the compiled executable, each
# in a fresh directory that the case's setup fills the same way, and the two runs must give the same stdout, stderr, exit status
# and the same tree afterwards (each path's kind, and a file's bytes). compiled_run.rb's worlds share one working directory,
# which a case that removes files would change under the second run. Used by tests/bc2cpp/run_nfcxx_link.sh and
# run_nfcxx_cache_check.sh.
#
#   world = MrbbcFixtureWorld.new(name, sources: [...], reference: SCRIPT, status: true)
#   world.check(label, args, stdin: "", env: {}, after: nil) { |dir| ... setup ... }
#     ARGS may be a lambda of the directory; AFTER runs after the run (to undo what the tree check cannot remove)
#   exit world.finish
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../bc2cpp/tools/script_world/reference_ruby'

class MrbbcFixtureWorld
  ROOT = File.expand_path('../..', __dir__)

  def initialize(name, sources:, reference:, status: true)
    @name = name
    @reference = File.expand_path(reference, ROOT)
    @work = File.join(ROOT, 'build/mrbbc-worlds', name)
    FileUtils.mkdir_p(@work)
    @dir = Dir.mktmpdir('world-', @work)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    @exe = ScriptWorldMrbbcBuild.build(sources: sources.map { |s| File.expand_path(s, ROOT) },
                                      output: File.join(@dir, name), return_status: status)
    puts format('mrbbc build to executable: %.3f s; %d bytes', Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
                File.size(@exe))
    @cases = 0
    @bad = 0
  end

  attr_reader :exe

  # the tree under DIR: [relative path, kind, bytes of a file / target of a link], sorted
  def self.tree(dir)
    Dir.glob('**/*', File::FNM_DOTMATCH, base: dir).reject { |p| File.basename(p) == '.' || p == '..' }.sort.map do |p|
      full = File.join(dir, p)
      if File.symlink?(full) then [p, 'link', File.readlink(full)]
      elsif File.directory?(full) then [p, 'dir']
      else [p, 'file', File.binread(full)]
      end
    end
  end

  # one run of COMMAND in a fresh directory set up by the block; the directory's name is replaced by DIR in the output
  def run(command, args, stdin, env, setup, after = nil)
    Dir.mktmpdir('case-', @dir) do |dir|
      setup&.call(dir)
      words = args.respond_to?(:call) ? args.call(dir) : args
      out, err, status = Open3.capture3(env, *command, *words, chdir: dir, stdin_data: stdin, binmode: true)
      mask = ->(text) { text.b.gsub(dir.b, 'DIR'.b) }
      result = [mask.call(out), mask.call(err), status.exitstatus || "signal #{status.termsig}", self.class.tree(dir)]
      after&.call(dir)
      result
    end
  end

  def check(label, args, stdin: '', env: {}, after: nil, &setup)
    @cases += 1
    ruby_env, ruby = ScriptWorldReferenceRuby.command(yjit: false)
    expected = run([*ruby, @reference], args, stdin, ruby_env.merge(env), setup, after)
    actual = run([@exe], args, stdin, env, setup, after)
    return if expected == actual

    @bad += 1
    what = %w[stdout stderr status tree].each_with_index.reject { |_, i| expected[i] == actual[i] }.map(&:first)
    puts "DIFF #{label}: #{what.join(', ')} differ"
    what.each do |w|
      i = %w[stdout stderr status tree].index(w)
      puts "  Ruby:  #{expected[i].inspect[0, 600]}"
      puts "  mrbbc: #{actual[i].inspect[0, 600]}"
    end
  end

  # times ARGS (best of REPEAT, process startup included) for both
  def bench(args, repeat: Integer(ENV.fetch('PATHB_BENCH_REPEAT', '3')), &setup)
    puts "benchmark: #{args.inspect} (best of #{repeat}; includes process startup)"
    { 'mrbbc' => [@exe], 'CRuby' => [RbConfig.ruby, @reference] }.each do |label, command|
      best = Array.new(repeat) do
        Dir.mktmpdir('bench-', @dir) do |dir|
          setup&.call(dir)
          started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
          Open3.capture3(*command, *args, chdir: dir, binmode: true)
          Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
        end
      end.min
      puts format('%s: %.6f s', label, best)
    end
  end

  def finish
    FileUtils.rm_rf(@dir)
    puts "cases: #{@cases - @bad}/#{@cases} give the same stdout, stderr, exit status and files mrbbc as CRuby"
    if @bad.zero? && @cases.positive?
      puts "PASS mrbbc #{@name}"
      0
    else
      puts "FAIL mrbbc #{@name}"
      1
    end
  end
end
