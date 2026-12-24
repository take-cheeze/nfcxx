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
    !helper.to_s.empty? && !ENV["NFCXX_ASM_CACHE"].to_s.empty? && (flags - ["--vectorize"]).empty? &&
      ["NFCXX_SSA_CHUNK_MB", "PATHB_QBE_TARGET"].all? { |name| ENV[name].to_s.empty? } &&
      RUBY_PLATFORM.match?(/\Ax86_64-linux/)
  end

  # Writes s_file from ir_file; false, with nothing done, when the helper is not to be used or fails. `check` gives the text
  # of the pathb_check helper.
  def run(helper, flags, s_file, ir_file, check)
    return false unless usable?(helper, flags)

    least = (ENV["NFCXX_SSA_APART_MIN"] || LEAST).to_i
    return false if File.size(ir_file) < least
    return false if File.read(ir_file).split(/^(?=\()/).sum { |form| form.start_with?("(function ") ? form.bytesize : 0 } < least

    cache = PathbAsmCache.open or return false
    keep = "#{ir_file}.keep"
    File.write(keep, cache.roots.map { |name| "#{name}\n" }.join)
    return false unless system(helper, *flags, "--keep=#{keep}", "-o", s_file, ir_file, in: File::NULL)

    asm = File.read(s_file)
    # (the module's tail, the weak marks and the helpers, starts after QBE's last line)
    at = asm.index("\n.section .note.GNU-stack") or return false
    at = asm.index("\n", at + 1) || asm.size
    File.write(s_file, asm + cache.finish(asm[0...at], asm[at..] || "", check))
    log = ENV["NFCXX_CACHE_LOG"]
    File.open(log, "a") { |f| f.puts "mrustc-ssa apart" } unless log.to_s.empty?
    true
  end
end
