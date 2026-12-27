#!/usr/bin/env ruby
# frozen_string_literal: true
# Persistent Ruby backend worker for mrustc-session.rb.
# Preloads monomir-to-pathb.rb and pathb-ssa-build once, then forks an isolated
# child per translate/ssa request so per-build state never leaks across builds.

require "fileutils"
require_relative "pathb-cg"

$stdout.sync = true
ROOT = File.expand_path("..", __dir__)

# Whether the code generator (tools/pathb-cg, or the QBE that is asked for) has `xbsf`: a small function is given to it, while this process loads. BSF_PROBE: its pid, nil or false.
def probe_bsf
  target = ENV["PATHB_QBE_TARGET"].to_s
  target = RUBY_PLATFORM if target.empty?
  return nil unless target.start_with?("amd64", "x86_64")

  qbe = PathbCg.used.first
  from, to = IO.pipe
  pid = spawn([qbe, qbe], "-t", "amd64_sysv", "-", in: from, out: File::NULL, err: File::NULL)
  from.close
  to.write("function l $probe(l %x) {\n@start\n %n =l xbsf %x\n ret %n\n}\n")
  pid
rescue SystemCallError
  nil
ensure
  to&.close
end
BSF_PROBE = probe_bsf
def bsf_supported
  $bsf_supported ||= BSF_PROBE && Process.wait2(BSF_PROBE).last.success? ? "1" : "0"
end

if defined?(RubyVM::YJIT) && RubyVM::YJIT.respond_to?(:enable) && ENV["PATHB_SSA_NO_YJIT"].to_s.empty?
  RubyVM::YJIT.enable
end

$monomir_preload_only = true
$pathb_ssa_build_preload_only = true
load File.join(ROOT, "scripts", "monomir-to-pathb.rb")
%w[monomir-std monomir-iter monomir-scalarize monomir-loops monomir-inline monomir-drops
   monomir-alloc monomir-offset monomir-vector monomir-copies monomir-loads
   monomir-bytes monomir-asm monomir-function-cache].each do |mod|
  require File.join(ROOT, "scripts", mod)
end
require File.join(ROOT, "scripts", "pathb-ssa-apart")
MONOMIR_MAIN = method(:main)   # (the SSA step has a main too)

# The state a build's child inherits from the builds before it (scripts/monomir-memo.rb, scripts/pathb-read-memo.rb):
# the scans of the dump and the forms of the IR that an edit left as they were. The worker learns a build's dump and
# IR after it has answered, so the next build finds them; NFCXX_SESSION_MEMO=0 turns the state off.
MEMO_DIR = if ENV["NFCXX_SESSION_MEMO"] != "0"
             require "tmpdir"
             Dir.mktmpdir("nfcxx-memo-")
           end
if MEMO_DIR
  $finishing = nil   # (the thread that waits for the last build's child, which writes here after its answer)
  at_exit do
    if Process.pid == MEMO_OWNER
      $finishing&.join(5)
      FileUtils.rm_rf(MEMO_DIR)
    end
  end
  MEMO_OWNER = Process.pid
  require_relative "monomir-memo"
  require_relative "pathb-read-memo"
  MonomirMemo.enable
  PathbReadMemo.enable
  extend PathbReadMemo
end

# The assembly cache's entries of the last build, read and checked once here: a path => the entry's text after its
# checksum line. The next build's translator and SSA step take an entry from this and open no file for it.
$nfcxx_asm_entries = nil
def learn_asm_entries(keys_text)
  lines = keys_text.to_s.lines(chomp: true)
  dir = lines.shift
  return if dir.to_s.empty?

  known = $nfcxx_asm_entries || {}
  entries = {}
  lines.each do |line|
    state, key, = line.split(" ", 3)
    next if state == "S" || key.to_s.empty?

    # (from the build's own cache or the store that all programs share)
    paths = PathbAsmEntry.paths(dir, key)
    path = paths.find { |file| known[file] }
    body = path ? known[path] : nil
    unless body
      path = paths.find { |file| File.file?(file) } or next
      checksum, body = File.binread(path).split("\n", 2)
      next unless body && checksum == Digest::SHA256.hexdigest(body)
    end
    entries[path] = body
  end
  $nfcxx_asm_entries = entries
rescue SystemCallError
  $nfcxx_asm_entries = nil
end

# What a build kept for the next one (MonomirMemo.keep), which its process writes after its answer.
def used_file = File.join(MEMO_DIR, "used")

def memo_learn(mir_text, keys_text = nil)
  return unless MEMO_DIR

  learn_asm_entries(keys_text) if keys_text
  monomir_learn(mir_text, MonomirMemo.take_used(used_file)) if mir_text && MonomirMemo.active?
  read = File.join(MEMO_DIR, "read.ir")
  if PathbReadMemo.state && File.file?(read)
    text = File.read(read)
    File.unlink(read)
    PathbReadMemo.learn(text) { |piece| read_forms(piece) }
  end
rescue StandardError, SystemExit => e
  # A state that cannot be learned is no state: the builds go on as they would outside a session.
  warn "mrustc-backend-session: memo off: #{e.class}: #{e.message}"
  PathbReadMemo.disable
  MonomirMemo.instance_variable_set(:@state, nil)
end

# A build's own worker ends with the build. It reads the state that the source's last build left in the cache, while the
# frontend runs, and when the build has ended a process of its own (scripts/monomir-memo-learn.rb) makes the next one.
MEMO_FILE = MEMO_DIR ? "" : ENV.delete("NFCXX_MEMO_FILE").to_s
unless MEMO_FILE.empty?
  require_relative "monomir-memo"
  MonomirMemo.enable
  memo_known = MonomirMemo.load_file(MEMO_FILE)
end
MEMO_KNOWN = memo_known ? true : false

def leave_memo(mir_text)
  dir = File.dirname(MEMO_FILE)
  FileUtils.mkdir_p(dir)
  dump = "#{MEMO_FILE}.#{Process.pid}.mir"
  used = "#{dump}.used"
  File.write(dump, mir_text)
  MonomirMemo.save_used(used)
  # (whoever reads the build's output does not wait for this)
  [$stdin, $stdout, $stderr].each { |io| io.reopen(File::NULL, io == $stdin ? "r" : "w") }
  Process.setpriority(Process::PRIO_PROCESS, 0, 10)
  require "rbconfig"
  system(RbConfig.ruby, "--disable-gems", "-r#{File.join(ROOT, "scripts", "nfcxx-iseq-cache.rb")}",
         File.join(ROOT, "scripts", "monomir-memo-learn.rb"), MEMO_FILE, dump, used)
rescue SystemCallError
  nil   # (the next build has the state before this one, or none)
ensure
  FileUtils.rm_f([dump, used]) if dump
end

# The SSA step, in pieces. A session's worker loads them now. A build's own worker needs the translator first, and is asked
# for it when the frontend ends: it loads the pieces until then, one by one, and what is still missing where it is needed
# (nothing, when the compiled helper does the step: scripts/pathb-ssa-apart.rb). Its function cache is one that every build
# with a worker of its own has.
SSA_PIECES = [
  -> { require File.join(ROOT, "scripts", "mrustc-relink") },   # (small ones first: a request waits for one at most)
  -> { require "json" },   # (the function cache's, which a child would load at every build)
  *(MEMO_DIR ? [] : [-> { require File.join(ROOT, "scripts", "pathb-function-cache") }]),
  *%w[pathb-ssa pathb-nothrow pathb-egraph pathb-ssa-qbe].map { |name| -> { require File.join(ROOT, "scripts", name) } },
  -> { load File.join(ROOT, "scripts", "pathb-ssa-build") },
  lambda do
    # (the files' digests one after another, as PathbFunctionCache#parse adds them itself: a worker's builds and a plain
    # build's then share the SSA function cache's version, which a build's own worker relies on, scripts/mrustc-monomir.sh)
    $pathb_ssa_source_digest =
      %w[pathb-ssa-build pathb-ssa.rb pathb-egraph.rb pathb-ssa-qbe.rb pathb-nothrow.rb pathb-function-cache.rb].map do |name|
        Digest::SHA256.file(File.join(ROOT, "scripts", name)).digest
      end.join
  end,
]
def load_ssa
  SSA_PIECES.shift.call until SSA_PIECES.empty?
end

if MEMO_DIR
  load_ssa
  bsf_supported
end
GC.compact if GC.respond_to?(:compact) && MEMO_DIR   # (for the builds to come: a build's own worker has one)

def read_request(io)
  count = io.gets("\0")
  return nil unless count

  n = Integer(count.chomp("\0"))
  Array.new(n) do
    field = io.gets("\0")
    abort "mrustc-backend-session: truncated request" unless field
    field.chomp("\0")
  end
end

def set_or_delete_env(key, val)
  if val.empty?
    ENV.delete(key)
  else
    ENV[key] = val
  end
end

# A build's own worker (no memo: scripts/mrustc-monomir.sh, backend_start) has one request, and no state to keep from it:
# the stages run in the worker itself. Their output goes where the child's does, and the answer to the driver after it.
def run_here(err_log)
  $answers_assembled = true   # (this process gets the request `assembled` too)
  answer = $stdout.dup
  $stdout.reopen(File::NULL, "w")
  $stderr.reopen(err_log, "a") unless err_log.empty?
  yield
  0
rescue SystemExit => e
  e.status
rescue StandardError, NotImplementedError => e
  $stderr.puts e.full_message(highlight: false)
  1
ensure
  $stderr.flush
  $stdout.reopen(answer)
  $stdout.sync = true
end

# The child of the session's next build, forked when the last one has been learned: the fork of a process of this size and
# its first page faults are then over when the request comes, which it reads from a pipe. It answers through another, so that nobody waits for the end of a process of this size either.
# ($spare: its pid and the two pipes.)
$spare = nil
def spare_child(ssa_fn_cache, ssa_helper = nil, ssa_flags = nil)
  drop_spare
  requests, send = IO.pipe
  answers, answer = IO.pipe
  # (a link may have been announced already. Its copy of the base is waited for, so that the child knows what to close.)
  link = $relinking&.value
  pid = fork do
    link&.forget
    send.close
    answers.close
    $stdin.reopen(File::NULL, "r")
    $stdout.reopen(File::NULL, "w")
    # (the hooks of the last build's kind, which cannot be taken out again: another kind has a new child, run_spare)
    require_relative "pathb-function-cache" if ssa_fn_cache == "1"
    # (what the last collection left to sweep, which the build's GC.disable would do)
    GC.disable
    GC.enable
    PathbSsaApart.prepare(ssa_helper, ssa_flags, MEMO_DIR) if ssa_helper
    $answers_assembled = true
    fields = read_request(requests)
    unless fields   # (the worker has ended, or has learned something since)
      PathbSsaApart.drop   # (it would still write its output, into the directory that the worker removes next)
      exit!(0)
    end
    requests.close
    child_status(fields[0], answer) { yield fields }
  end
  requests.close
  answer.close
  $spare = [pid, send, answers, ssa_fn_cache]
rescue SystemCallError, NotImplementedError
  $spare = nil
end

# The answers of a child that may have an assembler running.
$assembling = nil

def drop_spare
  return unless $spare

  pid, send, answers = $spare
  $spare = nil
  send.close
  answers.close
  Process.wait(pid)
end

# The end of a child, with the block's exit status and without the finalizers of all that it inherited.
def child_status(err_log, answer = nil)
  unless err_log.empty?
    $stderr.reopen(err_log, "a")
    STDERR.reopen(err_log, "a")
  end
  status = 0
  begin
    yield
  rescue SystemExit => e
    status = e.status
  rescue Exception => e   # rubocop:disable Lint/RescueException
    $stderr.puts e.full_message(highlight: false)
    status = 1
  end
  $stderr.flush
  PathbAsmStream.drop if status != 0 && defined?(PathbAsmStream)
  if answer
    now = Process.times
    answer.puts "#{status} #{((now.utime + now.stime + now.cutime + now.cstime) * 1000).round}"
    answer.puts(assembled? ? 0 : 1) if status.zero?   # (for a request `assembled`)
    answer.close
    MonomirMemo.save_used(used_file) if status.zero?
  end
  PathbSsaApart.drop   # (one that the build did not need, or that a failure left)
  exit!(status)
end

# [the exit status, its processor time in ms]
def run_spare(fields)
  pid, send, answers = $spare
  $spare = nil
  send.write([fields.size, *fields].map { |field| "#{field}\0" }.join)
  send.close
  status, used = answers.gets.to_s.split.map(&:to_i)
  $assembling&.close
  $assembling = answers
  if status
    $finishing = Process.detach(pid)
  else
    status = Process.wait2(pid)[1].exitstatus
  end
  [status || 1, used || 0]
end

def run_forked(err_log)
  return run_here(err_log) { yield } unless MEMO_DIR || $served

  pid = fork do
    $stdin.reopen(File::NULL, "r")
    $stdout.reopen(File::NULL, "w")
    child_status(err_log) { yield }
  end
  _, status = Process.wait2(pid)
  status.exitstatus || 1
end

# Whether the object that this process's assembler was writing is there (PathbAsmStream).
def assembled?
  return false unless defined?(PathbAsmStream) && PathbAsmStream.current

  done = PathbAsmStream.current.done?
  log = ENV["NFCXX_CACHE_LOG"].to_s
  File.open(log, "a") { |f| f.puts "mrustc-as #{done ? "streamed" : "failed"}" } unless log.empty?
  done
end

def ssa_flags_of(fields)
  at = fields.index("--")
  at ? fields.drop(at + 1) : []
end

# The translator and the SSA step of a build with a request's fields, in a process of its own (or a build's own worker).
def compile_build(fields)
  _, vec, cache_dir, cache_log, tr_fn_cache, ssa_fn_cache, obj_cache, ssa_jobs, as_path, partial_ld, ssa_helper, mir_file, ir_file, s_file, *extra_args = fields
  sep = extra_args.index("--") || extra_args.size
  own_args = extra_args[0...sep]
  ssa_flags = extra_args[(sep + 1)..] || []
  # The child ends with the build: for a dump of ordinary size nothing it allocates needs collecting, and a
  # collection marks the whole inherited heap, the memo with it (NFCXX_SESSION_GC=1 keeps the collector on).
  GC.disable if ENV["NFCXX_SESSION_GC"].to_s.empty? && (File.size?(mir_file) || 0) < 1_000_000
  ENV["MRUSTC_MONOMIR_VECTORIZE"] = vec
  ENV["MRUSTC_MONOMIR_BSF"] = bsf_supported
  set_or_delete_env("NFCXX_CACHE", cache_dir)
  set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
  set_or_delete_env("NFCXX_SSA_JOBS", ssa_jobs)
  set_or_delete_env("MRUSTC_AS", as_path)
  set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
  require_relative "pathb-object-cache" if obj_cache == "1"
  Object.send(:remove_const, :MonomirFunctionCache) if tr_fn_cache != "1" && defined?(MonomirFunctionCache)
  # The assembly cache needs both steps' hooks: the translator leaves functions out that the SSA step appends.
  if tr_fn_cache == "1" && ssa_fn_cache == "1" && obj_cache != "1" && ENV["NFCXX_NO_ASM_CACHE"].to_s.empty?
    ENV["NFCXX_ASM_CACHE"] = File.dirname(mir_file)
  else
    ENV.delete("NFCXX_ASM_CACHE")
  end
  # (a build's own worker starts the compiled SSA step here, beside the translator; a session's has done it)
  PathbSsaApart.prepare(ssa_helper, ssa_flags, File.dirname(ir_file)) if !MEMO_DIR && ENV["NFCXX_ASM_CACHE"]
  tr_rc = MONOMIR_MAIN.call([*own_args, mir_file, ir_file])
  PathbSsaApart.drop if tr_rc != 0
  exit(tr_rc) if tr_rc != 0
  start_relinking if !MEMO_DIR && !$served
  # Match mrustc-monomir.sh: only run parallel SSA when IR is large enough. (And not for one large function, which is one
  # process's work: the compiled step does that in less than half of the time.)
  use_parallel = File.size(ir_file) >= 262_144 && ssa_jobs != "1" &&
                 !(PathbSsaApart.usable?(ssa_helper, ssa_flags) && PathbSsaApart.lopsided?(File.read(ir_file)))
  PathbSsaApart.begin(ssa_helper, ssa_flags, ir_file) if ssa_fn_cache == "1" && !use_parallel
  # (their methods are looked up when they are called, so the function cache can be there before the SSA step)
  require_relative "pathb-function-cache" if ssa_fn_cache == "1"
  # (a child of run_forked answers with its end: there is nobody then to wait for an assembler)
  if ENV["NFCXX_ASM_CACHE"] && !use_parallel && !as_path.empty? && ENV["NFCXX_AS_STREAM"] != "0" && $answers_assembled
    PathbAsmStream.to = [as_path, File.join(File.dirname(s_file), "prog.o")]
  end
  if use_parallel
    load_ssa
    require_relative "pathb-ssa-parallel"
  end
  ENV["NFCXX_READ_MEMO_OUT"] = File.join(MEMO_DIR, "read.ir") if MEMO_DIR
  apart = ssa_fn_cache == "1" && !use_parallel &&
          PathbSsaApart.run(s_file)
  load_ssa unless apart
  ssa_rc = apart ? 0 : pathb_ssa_build_main([*ssa_flags, "-o", s_file, ir_file])
  if ssa_rc.zero?
    # What the driver did with grep and sed after each build: QBE's escaping of a hashed symbol's `$` undone in the
    # assembly, and the objects of the dump's crates listed.
    asm = File.read(s_file)
    stream = defined?(PathbAsmStream) && PathbAsmStream.current
    File.write(File.join(File.dirname(s_file), "assembling"), "") if stream && stream.finish(asm.bytesize)
    File.write(s_file, asm.gsub("_x24_", "$")) if asm.include?("_x24_")
    crates = File.read(mir_file).scan(/^crate "(.*)\.mir";$/).map { |m| "#{m[0]}.o\n" }.join
    File.write(File.join(File.dirname(mir_file), "crates"), crates)
  end
  exit(ssa_rc)
end

# The first build of a cache directory stores its functions' assembly while it links (warm_ssa_cache in mrustc-monomir.sh), and
# a little longer: an edit that comes at once takes less with them than without.
def wait_for_filling(cache)
  marker = File.join(cache, "mrustc", "filling")
  200.times do
    pid = File.read(marker).to_i
    break unless pid.positive?

    Process.kill(0, pid)
    sleep 0.002
  end
rescue SystemCallError
  nil   # (no marker, or no process)
end

WORKER = Process.pid
LINK_WAIT = 0.1   # (seconds from a session build's answer, or from its relink-ready, to its next request)
left = nil        # the dump of a build's own worker, to learn once the build has ended
# The link that a build has announced (relink-ready), whose copy of the base a thread makes while the build is compiled: the
# thread's value is the link. A session's worker only waits then, and starts it at once. A build's own worker translates
# first, which another thread of the process would slow down: it starts the thread for the SSA step, which is another
# process's work.
$relinking = nil    # the thread
$to_relink = nil    # what it is to do
def start_relinking
  return unless $to_relink

  fields = $to_relink
  $to_relink = nil
  $relinking = Thread.new do
    require_relative "mrustc-relink"
    link = MrustcRelink.new(*fields.first(5), fields.drop(5))
    link.prepare
    link
  end
end
drop_link = lambda do
  $to_relink = nil
  $relinking&.value&.drop
  $relinking = nil
end
at_exit { drop_link.call if Process.pid == WORKER }   # (an interrupt too: the copy is beside the program)
unmade = []       # those that found no base to use
$served = false   # (a second request is a build that is tried again: that one gets a process of its own)
# (the compiled SSA step of a build's own worker, which its request then finds started)
apart_dir, *apart = ENV.delete("NFCXX_SSA_APART_READY").to_s.lines(chomp: true)
PathbSsaApart.prepare(apart[0], apart.drop(1), apart_dir) if apart[0] && !$stdin.wait_readable(0)
SSA_PIECES.shift.call until SSA_PIECES.empty? || $stdin.wait_readable(0)
learn = nil       # what is left to do of the last build
loop do
  if learn && !$stdin.wait_readable(LINK_WAIT)
    learn.call
    learn = nil
  end
  fields = read_request($stdin) or break
  cmd = fields.shift
  case cmd
  when "bsf"
    puts bsf_supported
  when "translate"
    err_log, vec, bsf, cache_dir, cache_log, fn_cache, obj_cache, as_path, partial_ld, *args = fields
    rc = run_forked(err_log) do
      ENV["MRUSTC_MONOMIR_VECTORIZE"] = vec
      ENV["MRUSTC_MONOMIR_BSF"] = bsf
      ENV.delete("NFCXX_ASM_CACHE")
      set_or_delete_env("NFCXX_CACHE", cache_dir)
      set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
      set_or_delete_env("MRUSTC_AS", as_path)
      set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
      Object.send(:remove_const, :MonomirFunctionCache) if fn_cache != "1" && defined?(MonomirFunctionCache)
      require_relative "pathb-object-cache" if obj_cache == "1"
      exit(MONOMIR_MAIN.call(args))
    end
    puts rc
  when "ssa"
    err_log, cache_dir, cache_log, fn_cache, obj_cache, parallel, jobs, as_path, partial_ld, *args = fields
    rc = run_forked(err_log) do
      set_or_delete_env("NFCXX_CACHE", cache_dir)
      set_or_delete_env("NFCXX_CACHE_LOG", cache_log)
      set_or_delete_env("NFCXX_SSA_JOBS", jobs)
      ENV.delete("NFCXX_ASM_CACHE")
      set_or_delete_env("MRUSTC_AS", as_path)
      set_or_delete_env("MRUSTC_PARTIAL_LD", partial_ld)
      load_ssa
      require_relative "pathb-function-cache" if fn_cache == "1"
      require_relative "pathb-object-cache" if obj_cache == "1"
      require_relative "pathb-ssa-parallel" if parallel == "1"
      exit(pathb_ssa_build_main(args))
    end
    puts rc
  when "compile"
    err_log, _, _, cache_log, = fields
    mir_file = fields[11]
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    cpu = Process.times
    learn&.call
    learn = nil
    wait_for_filling(fields[2]) if fields[5] == "1"
    drop_spare if $spare && $spare[3] != fields[5]
    if $spare
      rc, used = run_spare(fields)
    else
      rc = run_forked(err_log) { compile_build(fields) }
      PathbAsmStream.drop if rc != 0 && defined?(PathbAsmStream)
      now = Process.times
      used = (((now.cutime + now.cstime) - (cpu.cutime + cpu.cstime)) * 1000).round   # (the child's and QBE's)
    end
    # (the dump is the driver's, which removes it once it has the answer)
    mir_text = (MEMO_DIR || !MEMO_FILE.empty?) && rc.zero? ? (File.read(mir_file) rescue nil) : nil
    keys_text = MEMO_DIR && rc.zero? ? (File.read(File.join(File.dirname(mir_file), "asm-keys")) rescue nil) : nil
    unless cache_log.empty?
      ms = ((Process.clock_gettime(Process::CLOCK_MONOTONIC) - started) * 1000).round
      File.open(cache_log, "a") { |f| f.puts "mrustc-backend #{ms}ms cpu=#{used}ms#{" memo" if MEMO_KNOWN}" } rescue nil
    end
    puts rc
    $served = true
    start_relinking
    MonomirMemo.disable if defined?(MonomirMemo) && MEMO_DIR.nil?   # (its values were the translation's: not for a second one)
    if MEMO_DIR
      # (once the build's link is done, which this process has a part in, or no request for one has come)
      learn = lambda do
        memo_learn(mir_text, keys_text) if rc.zero?
        spare_child(fields[5], fields[10], ssa_flags_of(fields)) { |request| compile_build(request) }
      end
    end
    left = mir_text if MEMO_DIR.nil?
  when "assembled"   # (after a build that left a file `assembling`)
    puts($assembling ? ($assembling.gets || 1).to_i : (assembled? ? 0 : 1))
    $assembling&.close
    $assembling = nil
  when "relink-ready"   # (no answer: the driver goes on to the assembler)
    drop_link.call
    $to_relink = fields
    start_relinking if MEMO_DIR
  when "relink"
    start_relinking
    relink = $relinking&.value
    $relinking = nil
    done = relink ? relink.link : "no request"
    relink&.keep unless done == true
    # (before the answer, which can be the end of the build)
    File.open(fields[0], "a") { |f| f.puts "mrustc-relink #{done == true ? "ok" : done}" } unless fields[0].empty?
    puts(done == true ? 0 : 1)
    # (a build's own worker does it when the build has ended: its driver runs the linker now)
    unmade << relink if done != true && relink&.make_later
    unmade.shift.start if MEMO_DIR && !unmade.empty?
    learn&.call
    learn = nil
  when "learn"
    # The dump of a build that this worker did not do (session_learn in mrustc-monomir.sh), and what
    # converts the next one: the compiled SSA step, or an empty name, and its flags. It has no answer.
    mir_text = MEMO_DIR ? (File.read(fields[0]) rescue nil) : nil
    learn = nil
    if mir_text
      memo_learn(mir_text)
      spare_child("1", fields[1], fields.drop(2)) { |request| compile_build(request) }
    end
  else
    puts 2
  end
end
drop_spare
drop_link.call
unmade.each(&:start)
PathbSsaApart.drop   # (one that no request came for)
leave_memo(left) if left
