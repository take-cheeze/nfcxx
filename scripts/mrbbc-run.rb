#!/usr/bin/env ruby
# frozen_string_literal: true
# The slow path of scripts/mrbbc-run: run a Ruby script as a native executable that mrbbc compiles the first time and a
# persistent cache keeps (docs/notes/mrbbc-run.md). scripts/mrbbc-run runs a fresh cached executable itself (no Ruby starts)
# and comes here otherwise.
#
#   ruby scripts/mrbbc-run.rb SCRIPT [ARGS...]           run SCRIPT: the cached executable when it is up to date, else build
#                                                         it (or not: MRBBC_RUN) and run it, or run SCRIPT under CRuby
#   ruby scripts/mrbbc-run.rb --build-only SCRIPT         build the cache entry of SCRIPT and exit (the child the above runs)
#   ruby scripts/mrbbc-run.rb --ir-only SCRIPT            write SCRIPT's Path B IR into its entry (program.ir) and exit, or
#                                                         exit 1 when SCRIPT is refused (the child an interpreted run runs)
#   ruby scripts/mrbbc-run.rb --build-nfcast-rb           build the nfcast-rb host unless it is up to date, and exit
#
# The entry of SCRIPT is CACHE/KEY, KEY the SHA-256 of "mrbbc-run 1", SCRIPT's real path, this checkout and MRBBC_VALUE
# (scripts/mrbbc-run computes the same). It holds `program` and its stamp (scripts/nfcxx-mrbbc.rb), `program.ir` (the Path B
# IR the program was built from, or that an interpreted run made), `build.log`, `ir.log` and `check.log` (the last IR step
# and nfcast-rb's check of the IR), and `refused` when mrbbc could not compile SCRIPT: `program` is then a two-line shell
# script that runs SCRIPT under CRuby, with the same stamp, so the refusal is remembered until an input changes.
#
# The interpreter: nfcast-rb (lib/ast/rb, docs/notes/nfcast-rb.md) runs the same IR at once, and compiles it behind the run
# (its own tier, NFCAST_RB_*). When SCRIPT's program is missing or stale, auto and background run SCRIPT there while the
# native build goes on in a detached process, provided the host (MRBBC_RUN_NFCAST_RB) is built and up to date and takes the
# IR. Otherwise they do as before: auto builds first, background runs CRuby.
#   MRBBC_RUN_CACHE   the cache directory (default ${XDG_CACHE_HOME:-~/.cache}/nfcxx-mrbbc-run), made 0700; one another user
#                     can write to is refused, as its executables are run
#   MRBBC_RUN         auto (default): the program when it is up to date; else, with the nfcast-rb host, run SCRIPT
#                     interpreted now and build in a detached process for the next run, and without it build, then run;
#                     background: as auto, but without the host run SCRIPT under CRuby now (and build in the background);
#                     interp: always nfcast-rb (built here when missing or stale), building the program in the background as
#                     auto does; ruby: always CRuby; mrbbc: the compiled executable or an error
#   MRBBC_RUN_NFCAST_RB  the nfcast-rb host (default build/nfcast-rb/nfcast-rb, scripts/nfcast-rb-build.rb), used when its
#                     stamp is up to date; a stale one is rebuilt in the background (in the foreground for interp)
#   NFCAST_RB_CACHE   the interpreter's own cache of compiled code (default CACHE/nfcast-rb)
#   MRBBC_RUN_VERBOSE=1  say on stderr when a build starts, and why a script runs under CRuby
#   RUBY              the CRuby that runs a refused script (default: ruby on PATH)
require 'digest'
require 'fileutils'
require 'shellwords'
require 'rbconfig'
require_relative 'nfcxx-mrbbc'
require_relative 'nfcast-rb-build'

module MrbbcRun
  module_function

  ROOT = NfcxxMrbbc::ROOT
  MODES = %w[auto background interp ruby mrbbc].freeze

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
    backend = ENV['MRBBC_BACKEND'].to_s  # (qbe's key is the key of an entry made before there was a choice)
    backend = %w[qbe].include?(backend) || backend.empty? ? '' : "#{backend}\n"
    Digest::SHA256.hexdigest("mrbbc-run 1\n#{script}\n#{ROOT}\n#{value}\n#{backend}")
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

  # NAME: the script as the command line named it, which is its $0 however it runs (CRuby's, the program's argv[0], and
  # nfcast-rb's --progname)
  def exec_ruby(name, args)
    exec(*ruby_command, name, *args)
  end

  def spawn_detached(*args)
    pid = Process.spawn(RbConfig.ruby, __FILE__, *args, in: File::NULL, %i[out err] => File::NULL, pgroup: true)
    Process.detach(pid)
  end

  # the nfcast-rb host
  def host = ENV.fetch('MRBBC_RUN_NFCAST_RB', NfcastRbBuild::DEFAULT)

  # The nfcast-rb host to run an interpreted SCRIPT with, or nil. It must be up to date (NfcastRbBuild's stamp). In mode
  # interp a missing or stale host is built here; in the others, a host that was built once and has gone stale is rebuilt in
  # the background for a later run, and a host never built stays so (scripts/nfcast-rb-build.rb builds it).
  def interp_host(mode)
    unless ENV.fetch('MRBBC_VALUE', '8') == '8'
      abort 'mrbbc-run: MRBBC_RUN=interp needs MRBBC_VALUE=8 (nfcast-rb)' if mode == 'interp'
      return nil
    end
    return host if NfcastRbBuild.up_to_date?(host)

    if mode == 'interp'
      say "building nfcast-rb (#{host})"
      log = File.join(cache_root, 'nfcast-rb-build.log')
      ok = system(RbConfig.ruby, __FILE__, '--build-nfcast-rb', in: File::NULL, %i[out err] => [log, 'w'])
      abort "mrbbc-run: building nfcast-rb failed; see #{log}" unless ok
      return host
    end
    if File.exist?(NfcxxMrbbc.stamp_path(host))
      say "nfcast-rb (#{host}) is stale; rebuilding it in the background"
      spawn_detached('--build-nfcast-rb')
    else
      say "nfcast-rb is not built (ruby scripts/nfcast-rb-build.rb); no interpreted run"
    end
    nil
  end

  # build the host unless it is up to date (under a lock: concurrent runs build it once)
  def build_nfcast_rb
    FileUtils.mkdir_p(File.dirname(host))
    File.open("#{host}.lock", File::RDWR | File::CREAT, 0o600) do |lock|
      lock.flock(File::LOCK_EX)
      NfcastRbBuild.build(host) unless NfcastRbBuild.up_to_date?(host)
    end
    0
  end

  # run SCRIPT in nfcast-rb on the IR IR; its compiled tier caches under the cache directory unless NFCAST_RB_CACHE says
  def exec_interp(host, ir, name, args)
    env = ENV['NFCAST_RB_CACHE'].to_s.empty? ? { 'NFCAST_RB_CACHE' => File.join(cache_root, 'nfcast-rb') } : {}
    exec(env, host, "--progname=#{name}", ir, *args)
  end

  # Run SCRIPT interpreted when MODE wants it and the host is there, and the program EXE is not FRESH (or MODE is interp):
  # the native build goes on in a detached process. A script refused before or by the lowering runs under CRuby. Returns
  # (without running anything) when there is no host, or when the interpreter does not take the IR (`nfcast-rb --check`:
  # a construct of the IR it does not implement yet), so the run goes on as without the interpreter; MRBBC_RUN=interp
  # fails then.
  def run_interpreted(mode, entry, exe, fresh, script, name, args)
    return unless mode == 'interp' || (!fresh && %w[auto background].include?(mode))

    host = interp_host(mode)
    return unless host

    ir = File.join(entry, 'program.ir')
    if fresh && File.exist?(File.join(entry, 'refused'))
      say "mrbbc cannot compile #{script}; running it under CRuby (see #{entry}/build.log)"
      exec(exe, *args)
    end
    unless fresh && File.file?(ir)
      spawn_detached('--build-only', script) unless fresh
      log = File.join(entry, 'ir.log')
      unless system(RbConfig.ruby, __FILE__, '--ir-only', script, in: File::NULL, %i[out err] => [log, 'w'])
        say "mrbbc cannot compile #{script}; running it under CRuby (see #{log})"
        exec_ruby(name, args)
      end
    end
    check = File.join(entry, 'check.log')
    unless system(host, '--check', ir, in: File::NULL, %i[out err] => [check, 'w'])
      abort "mrbbc-run: nfcast-rb cannot run #{script}; see #{check}" if mode == 'interp'
      say "nfcast-rb cannot run #{script} (see #{check}); no interpreted run"
      return
    end
    say "running #{script} in nfcast-rb#{fresh ? '' : '; building it in the background'}"
    exec_interp(host, ir, name, args)
  end

  def run(name, script, args)
    mode = ENV['MRBBC_RUN'].to_s
    mode = 'auto' if mode.empty?
    abort "mrbbc-run: MRBBC_RUN must be #{MODES.join(', ')}" unless MODES.include?(mode)
    exec_ruby(name, args) if mode == 'ruby'

    entry = File.join(cache_root, key(script))
    begin
      ensure_private_dir(cache_root)
      ensure_private_dir(entry)
    rescue StandardError => e
      abort "mrbbc-run: #{e.message}" if %w[mrbbc interp].include?(mode)
      say "#{e.message}; running #{script} under CRuby"
      exec_ruby(name, args)
    end
    exe = File.join(entry, 'program')
    fresh = NfcxxMrbbc.up_to_date!(exe, settings(script))
    run_interpreted(mode, entry, exe, fresh, script, name, args)
    unless fresh
      if mode == 'background'
        say "building #{script} in the background; this run is CRuby's"
        spawn_detached('--build-only', script)
        exec_ruby(name, args)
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
    # a refused script's program is a shell script, which runs SCRIPT by its real path
    exec(refused ? exe : [exe, name], *args)
  end

  # Write SCRIPT's IR into its entry (program.ir, atomically), as the build makes it (ScriptWorldMrbbcBuild.lower_ir).
  # Exits 1, the reason on stderr, when SCRIPT is refused (precheck) or the lowering fails.
  def ir_only(script)
    entry = File.join(cache_root, key(script))
    ensure_private_dir(cache_root)
    ensure_private_dir(entry)
    ENV['BUNDLE_GEMFILE'] ||= File.join(ROOT, 'Gemfile')
    require 'bundler/setup'
    reason = precheck(script)
    abort "refused: #{reason}" if reason

    ir = File.join(entry, 'program.ir')
    Dir.mktmpdir('.ir-', entry) do |dir|
      File.binwrite("#{ir}.#{Process.pid}", ScriptWorldMrbbcBuild.lower_ir(sources: [script], dir: dir))
    end
    File.rename("#{ir}.#{Process.pid}", ir)
    0
  ensure
    FileUtils.rm_f("#{ir}.#{Process.pid}") if ir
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

        NfcxxMrbbcBuild.build(exe, sources: [script], settings: settings, inputs: extra_inputs(script), keep: [script],
                              ir_output: File.join(entry, 'program.ir'))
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
  exit MrbbcRun.build_nfcast_rb if ARGV == ['--build-nfcast-rb']
  step = ARGV.first if %w[--build-only --ir-only].include?(ARGV.first)
  ARGV.shift if step
  abort 'usage: mrbbc-run.rb [--build-only|--ir-only] SCRIPT [ARGS...]' if ARGV.empty?
  name = ARGV.shift
  abort "mrbbc-run: #{name}: no such file" unless File.file?(name)
  script = File.realpath(name)
  exit MrbbcRun.build_only(script) if step == '--build-only'
  exit MrbbcRun.ir_only(script) if step == '--ir-only'

  MrbbcRun.run(name, script, ARGV)
end
