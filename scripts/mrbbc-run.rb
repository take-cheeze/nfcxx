#!/usr/bin/env ruby
# frozen_string_literal: true
# The slow path of scripts/mrbbc-run: run a Ruby script as a native executable that mrbbc compiles the first time and a
# persistent cache keeps (docs/notes/mrbbc-run.md). scripts/mrbbc-run runs a fresh cached executable itself (no Ruby starts)
# and comes here otherwise.
#
#   ruby scripts/mrbbc-run.rb SCRIPT [ARGS...]           run SCRIPT: the cached executable when it is up to date, else build
#                                                         it (or not: MRBBC_RUN) and run it, or run SCRIPT under CRuby
#   ruby scripts/mrbbc-run.rb --build-only SCRIPT         build the cache entry of SCRIPT and exit (the child the above runs)
#
# The entry of SCRIPT is CACHE/KEY, KEY the SHA-256 of "mrbbc-run 1", SCRIPT's real path, this checkout and MRBBC_VALUE
# (scripts/mrbbc-run computes the same). It holds `program` and its stamp (scripts/nfcxx-mrbbc.rb), `build.log`, and
# `refused` when mrbbc could not compile SCRIPT: `program` is then a two-line shell script that runs SCRIPT under CRuby, with
# the same stamp, so the refusal is remembered until an input changes.
#   MRBBC_RUN_CACHE   the cache directory (default ${XDG_CACHE_HOME:-~/.cache}/nfcxx-mrbbc-run), made 0700; one another user
#                     can write to is refused, as its executables are run
#   MRBBC_RUN         auto (default): build when missing or stale, then run; background: run SCRIPT under CRuby now and build
#                     in a detached process for the next run; ruby: always CRuby; mrbbc: the compiled executable or an error
#   MRBBC_RUN_VERBOSE=1  say on stderr when a build starts, and why a script runs under CRuby
#   RUBY              the CRuby that runs a refused script (default: ruby on PATH)
require 'digest'
require 'fileutils'
require 'shellwords'
require 'rbconfig'
require_relative 'nfcxx-mrbbc'

module MrbbcRun
  module_function

  ROOT = NfcxxMrbbc::ROOT
  MODES = %w[auto background ruby mrbbc].freeze

  def cache_root
    dir = ENV['MRBBC_RUN_CACHE'].to_s
    return dir unless dir.empty?

    base = ENV['XDG_CACHE_HOME'].to_s
    base = File.join(Dir.home, '.cache') if base.empty?
    File.join(base, 'nfcxx-mrbbc-run')
  end

  def key(script)
    value = ENV['MRBBC_VALUE'].to_s
    value = '8' if value.empty?
    Digest::SHA256.hexdigest("mrbbc-run 1\n#{script}\n#{ROOT}\n#{value}\n")
  end

  # mkdir -p DIR (0700 for what is made here); refuse a directory another user owns or can write to
  def ensure_private_dir(dir)
    FileUtils.mkdir_p(dir, mode: 0o700)
    st = File.stat(dir)
    raise "#{dir} is owned by another user" unless st.owned?
    raise "#{dir} can be written by other users" if st.mode.anybits?(0o022)
  end

  def verbose? = ENV['MRBBC_RUN_VERBOSE'] == '1'

  def say(message)
    warn "mrbbc-run: #{message}" if verbose?
  end

  def ruby_command = [ENV.fetch('RUBY', 'ruby')]

  def settings(script)
    require_relative 'nfcxx-mrbbc-build'
    NfcxxMrbbcBuild.settings(["mrbbc-run #{script}"])
  end

  # the files beside the build's own that the entry goes stale against: SCRIPT, and the code that decides how it is built
  def extra_inputs(script)
    [script, __FILE__, File.join(__dir__, 'mrbbc-run'), File.join(__dir__, 'nfcxx-mrbbc-build.rb')]
  end

  EVAL_NAMES = %i[eval class_eval module_eval instance_eval].freeze

  # Why SCRIPT should run under CRuby although mrbbc compiles it, or nil. mrbbc compiles an eval of a String into a call that
  # raises NotImplementedError when it runs (tools/mrbbc/mrb_lower.cpp, mrbbc_eval_string: a large program's paths that never
  # run one still compile); a run mode cannot fall back once the program has started, so a script that names one (Kernel#eval,
  # or class_eval, module_eval or instance_eval with an argument and no block) is refused before the build.
  def precheck(script)
    require 'prism'
    result = Prism.parse_file(script)
    return nil unless result.success? # mrbbc reports the syntax error itself

    found = nil
    visit = lambda do |node|
      return if found || node.nil?

      if node.is_a?(Prism::CallNode) && EVAL_NAMES.include?(node.name) && node.arguments && !node.block
        found = "line #{node.location.start_line}: #{node.name} of a String (a closed world has no eval)"
        return
      end
      node.compact_child_nodes.each { |child| visit.call(child) }
    end
    visit.call(result.value)
    found
  end

  def exec_ruby(script, args)
    exec(*ruby_command, script, *args)
  end

  def run(script, args)
    mode = ENV['MRBBC_RUN'].to_s
    mode = 'auto' if mode.empty?
    abort "mrbbc-run: MRBBC_RUN must be #{MODES.join(', ')}" unless MODES.include?(mode)
    exec_ruby(script, args) if mode == 'ruby'

    entry = File.join(cache_root, key(script))
    begin
      ensure_private_dir(cache_root)
      ensure_private_dir(entry)
    rescue StandardError => e
      abort "mrbbc-run: #{e.message}" if mode == 'mrbbc'
      say "#{e.message}; running #{script} under CRuby"
      exec_ruby(script, args)
    end
    exe = File.join(entry, 'program')
    unless NfcxxMrbbc.up_to_date!(exe, settings(script))
      if mode == 'background'
        say "building #{script} in the background; this run is CRuby's"
        pid = Process.spawn(RbConfig.ruby, __FILE__, '--build-only', script, in: File::NULL, %i[out err] => File::NULL,
                            pgroup: true)
        Process.detach(pid)
        exec_ruby(script, args)
      end
      say "building #{script} (#{entry})"
      ok = system(RbConfig.ruby, __FILE__, '--build-only', script, in: File::NULL, out: File::NULL)
      abort "mrbbc-run: building #{script} failed; see #{entry}/build.log" unless ok
    end
    refused = File.exist?(File.join(entry, 'refused'))
    if refused
      abort "mrbbc-run: mrbbc cannot compile #{script} (MRBBC_RUN=mrbbc); see #{entry}/build.log" if mode == 'mrbbc'
      say "mrbbc cannot compile #{script}; running it under CRuby (see #{entry}/build.log)"
    end
    exec(exe, *args)
  end

  # build SCRIPT's entry, under the entry's lock (a second build of the same entry waits, then finds it up to date)
  def build_only(script)
    entry = File.join(cache_root, key(script))
    ensure_private_dir(cache_root)
    ensure_private_dir(entry)
    File.open(File.join(entry, '.lock'), File::RDWR | File::CREAT, 0o600) do |lock|
      lock.flock(File::LOCK_EX)
      exe = File.join(entry, 'program')
      settings = settings(script)
      return 0 if NfcxxMrbbc.up_to_date!(exe, settings)

      # the log of this build (opened under the lock: a run that waited for it leaves it alone)
      log = File.open(File.join(entry, 'build.log'), 'w')
      $stdout.reopen(log)
      $stderr.reopen(log)
      refused = File.join(entry, 'refused')
      FileUtils.rm_f(refused)
      ENV['BUNDLE_GEMFILE'] ||= File.join(ROOT, 'Gemfile')
      require 'bundler/setup'
      begin
        reason = precheck(script)
        raise "refused: #{reason}" if reason

        NfcxxMrbbcBuild.build(exe, sources: [script], settings: settings, inputs: extra_inputs(script), keep: [script])
        puts "built #{exe}"
      rescue SystemExit, StandardError => e
        # mrbbc refused the script (or the build failed): remember it with a CRuby stand-in that goes stale like the program
        puts "not compiled: #{e.message}"
        File.write(refused, "#{e.message}\n")
        File.write("#{exe}.tmp", "#!/bin/sh\nexec \"${RUBY:-ruby}\" #{Shellwords.escape(script)} \"$@\"\n")
        File.chmod(0o700, "#{exe}.tmp")
        File.rename("#{exe}.tmp", exe)
        inputs = NfcxxMrbbcBuild.stamp_inputs($LOADED_FEATURES + extra_inputs(script), keep: [script])
        NfcxxMrbbc.write_stamp(exe, settings, inputs)
      end
    end
    0
  end
end

if $PROGRAM_NAME == __FILE__
  build = ARGV.first == '--build-only'
  ARGV.shift if build
  abort 'usage: mrbbc-run.rb [--build-only] SCRIPT [ARGS...]' if ARGV.empty?
  script = ARGV.shift
  abort "mrbbc-run: #{script}: no such file" unless File.file?(script)
  script = File.realpath(script)
  exit MrbbcRun.build_only(script) if build

  MrbbcRun.run(script, ARGV)
end
