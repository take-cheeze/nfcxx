# frozen_string_literal: true
# The SSA step of an edit by the compiled helper (build/mrbbc-scripts/pathb-ssa-build), for scripts/mrustc-backend-session.rb:
# where the functions that the assembly cache did not restore are large, the helper converts them in less time than the
# worker's Ruby, a process of its own included. The helper has no hooks, so what they do is done around it: it is told what
# the restored functions name, which its prune then keeps (--keep), and their assembly is appended after (PathbAsmCache), where
# the new functions' entries are stored too.
module PathbSsaApart
  # The least text of functions, in bytes. (At 60 KB the helper takes 45 ms and Ruby 75, at 20 KB they are even.)
  LEAST = 32_768   # (NFCXX_SSA_APART_MIN sets another, for the tests)

  module_function

  def usable?(helper, flags)
    !helper.to_s.empty? && (flags - ["--vectorize"]).empty? &&
      ["NFCXX_SSA_CHUNK_MB", "PATHB_QBE_TARGET"].all? { |name| ENV[name].to_s.empty? } &&
      RUBY_PLATFORM.match?(/\Ax86_64-linux/)
  end

  def function_sizes(ir)
    ir.split(/^(?=\()/).filter_map { |form| form.bytesize if form.start_with?("(function ") }
  end

  # Whether one function is so much of the module that several processes would wait for the one that has it.
  def lopsided?(ir)
    sizes = function_sizes(ir)
    sizes.any? && sizes.max * 3 > sizes.sum
  end

  # A helper that is started before there is something to convert: its start and its first reads are over then. It reads the
  # names to keep and the IR from pipes, so it waits, and ends when nobody is left to write to them.
  class Waiting
    attr_reader :use

    # What it is for: another helper, or other flags, need another process.
    def self.use(helper, flags)
      st = File.stat(helper)
      [helper, flags, st.ino, st.size, st.mtime.to_r]
    end

    def initialize(helper, flags, dir)
      @use = Waiting.use(helper, flags)
      @out = File.join(dir, "apart-#{Process.pid}.s")   # (one that nobody used can still be ending)
      @err = File.join(dir, "apart-#{Process.pid}.err")
      names, @names = IO.pipe
      ir, @ir = IO.pipe
      @pid = spawn(helper, *flags, "--keep=/dev/fd/3", "-o", @out, "/dev/stdin", 3 => names, in: ir, out: File::NULL, err: @err)
      [names, ir].each(&:close)
    end

    # The assembly, or nil when the helper fails. The block runs beside it.
    def convert(names, ir)
      @names.write(names)
      @names.close
      @ir.write(ir)
      @ir.close
      yield if block_given?
      ok = Process.wait2(@pid)[1].success?
      @pid = nil
      $stderr.write(File.read(@err))
      ok ? File.read(@out) : nil
    rescue Errno::EPIPE   # (it ended before it had read everything)
      drop
      nil
    ensure
      [@out, @err].each { |file| File.unlink(file) if File.exist?(file) }
    end

    def drop
      return unless @pid

      [@names, @ir].each { |io| io.close unless io.closed? }
      Process.kill(:KILL, @pid)
      Process.wait(@pid)
      @pid = nil
    end
  end

  @waiting = nil

  # Starts the helper for a build that may need it.
  def prepare(helper, flags, dir)
    return unless usable?(helper, flags)
    return if @waiting && @waiting.use == Waiting.use(helper, flags)

    @waiting&.drop
    @waiting = nil
    @waiting = Waiting.new(helper, flags, dir)
  rescue SystemCallError
    nil
  end

  def drop
    @waiting&.drop
    @waiting = nil
  end

  # Writes s_file from ir_file; false, with nothing done, when the helper is not to be used or fails. `check` gives the text
  # of the pathb_check helper; the block makes that ready, while the helper runs.
  def run(helper, flags, s_file, ir_file, check, &beside)
    return false if ENV["NFCXX_ASM_CACHE"].to_s.empty? || !usable?(helper, flags)

    least = (ENV["NFCXX_SSA_APART_MIN"] || LEAST).to_i
    return false if File.size(ir_file) < least
    ir = File.read(ir_file)
    return false if function_sizes(ir).sum < least

    cache = PathbAsmCache.open or return false
    prepare(helper, flags, File.dirname(ir_file))
    return false unless @waiting

    asm = @waiting.convert(cache.roots.map { |name| "#{name}\n" }.join, ir, &beside)
    @waiting = nil
    return false unless asm

    # (the module's tail, the weak marks and the helpers, starts after QBE's last line)
    at = asm.index("\n.section .note.GNU-stack") or return false
    at = asm.index("\n", at + 1) || asm.size
    File.write(s_file, asm + cache.finish(asm[0...at], asm[at..] || "", check))
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc-ssa apart" } unless log.to_s.empty?
    true
  ensure
    drop
  end
end
