# frozen_string_literal: true

require_relative 'branch_hints'

# BRANCH_PROFILE: profile-guided hints for the program's own conditional branches (JMPIF / JMPNOT / JMPNIL: `if`,
# `unless`, `while`, `&&`, `||`, case arms), which BRANCH_HINTS (branch_hints.rb) leaves bare because no static rule can
# predict them. A branch is named by its irep's code digest and its bytecode address (BranchProfile.key), which stay the
# same from one bc2cpp run to the next: the same branch compiled into several copies (CALL_INLINE, block bodies) is
# one key, and its counts are their sum.
#
#   BC2CPP_BRANCH_MARKS=1        the counting build: each program branch becomes
#                                  { if (C) { bc2cpp_br_t(); goto L; } bc2cpp_br_n(); } /* bc2cpp-br KEY */
#                                on its one line. Built with `nfcxx --profile-ir`, the .cg's call records of the two
#                                probes give each line's taken and fall-through counts exactly (the per-line Ir counts
#                                instructions, not executions, so they cannot).
#   BC2CPP_BRANCH_PROFILE=FILE   the hinted build: scripts/bc2cpp/branch_profile_from_cg.rb's output (`KEY TAKEN NOT`
#                                per line). A branch whose minority side runs at most BIAS of the time is predicted
#                                (mrb_likely / mrb_unlikely on the jump condition); an arm that never ran while the
#                                branch ran at least COLD_MIN times is also a cold arm (BC2CPP_COLD_ARM).
#   BC2CPP_BRANCH_PROFILE_MIN=N        executions a branch needs to be hinted (default 1000)
#   BC2CPP_BRANCH_PROFILE_BIAS=F       the minority side's largest share for a hint (default 0.1)
#   BC2CPP_BRANCH_PROFILE_COLD_MIN=N   executions a branch needs before a never-run arm is cold (default 10000;
#                                      0 turns cold arms off)
#
# Neither set: the text is what it was without this file. BC2CPP_BRANCH_HINTS=0 drops the hints and cold arms (the
# markers stay, they are not hints). See docs/notes/bc2cpp-branch-profile.md.
module BranchProfile
  module_function

  MARK = 'bc2cpp-br'

  # Definitions of the counting build's probes, one per translation unit (weak, so the shards link). noinline keeps a
  # call, and so a call record, per probe site.
  PROBES = <<~CPP
    #ifndef BC2CPP_BR_PROBES
    #define BC2CPP_BR_PROBES
    extern "C" __attribute__((weak, noinline)) void bc2cpp_br_t(void) { __asm__ volatile(""); }
    extern "C" __attribute__((weak, noinline)) void bc2cpp_br_n(void) { __asm__ volatile(""); }
    #endif
  CPP

  # A marked branch and a hinted one, as `branch` writes them; `plain` turns either back into `if (C) goto L;`.
  MARKED = %r{^( *)\{ if \((.*)\) \{ bc2cpp_br_t\(\); goto (\w+); \} bc2cpp_br_n\(\); \} /\* bc2cpp-br (\S+) \*/$}
  HINTED = %r{^( *)if \(mrb_(?:un)?likely\((.*)\)\) (?:\{ (?:BC2CPP_COLD_ARM )?goto (\w+); \}|goto (\w+);(?: else \{ BC2CPP_COLD_ARM \})?) /\* BRANCH_PROFILE \S+ \*/$}

  def plain(text)
    return text unless text.include?("/* #{MARK} ") || text.include?('/* BRANCH_PROFILE ')

    text.gsub(MARKED) { "#{::Regexp.last_match(1)}if (#{::Regexp.last_match(2)}) goto #{::Regexp.last_match(3)};" }
        .gsub(HINTED) do
          m = ::Regexp.last_match
          "#{m[1]}if (#{m[2]}) goto #{m[3] || m[4]};"
        end
  end

  # The size of `text` without the marks and hints: shard_output.rb balances its shards by it, so that a counting or
  # hinted build places every method in the same shard as the plain build.
  def plain_bytesize(text)
    plain(text).bytesize
  end

  def marks?
    ENV['BC2CPP_BRANCH_MARKS'] == '1'
  end

  def prelude
    marks? ? PROBES : ''
  end

  def key(irep, insn)
    "#{irep.content_digest}:#{insn.addr}"
  end

  # KEY => [taken, not_taken], read once per path.
  def counts
    path = ENV['BC2CPP_BRANCH_PROFILE'].to_s
    return nil if path.empty?

    @counts ||= {}
    @counts[path] ||= File.readlines(path, chomp: true).each_with_object({}) do |line, table|
      next if line.empty? || line.start_with?('#')

      k, taken, not_taken = line.split
      table[k] = [Integer(taken), Integer(not_taken)]
    end
  end

  def setting(name, default)
    value = ENV[name].to_s
    value.empty? ? default : Float(value)
  end

  # :taken / :not_taken (the side that dominates), with cold: true when the other side never ran; nil for no hint.
  def prediction(k)
    table = counts or return nil
    taken, not_taken = table[k]
    return nil unless taken

    total = taken + not_taken
    return nil if total.zero? || total < setting('BC2CPP_BRANCH_PROFILE_MIN', 1000)

    bias = setting('BC2CPP_BRANCH_PROFILE_BIAS', 0.1)
    side = if not_taken <= total * bias then :taken
           elsif taken <= total * bias then :not_taken
           end
    return nil unless side

    cold_min = setting('BC2CPP_BRANCH_PROFILE_COLD_MIN', 10_000)
    minority = side == :taken ? not_taken : taken
    { side: side, cold: cold_min.positive? && minority.zero? && total >= cold_min }
  end

  # The statement for the program branch `if (cond) goto target;`, as `indent` + text + "\n".
  def branch(irep, insn, cond, target, indent = '  ')
    plain = "#{indent}if (#{cond}) goto #{target};"
    marked = marks?
    hint = BranchHints.on? && !marked ? prediction(key(irep, insn)) : nil
    return "#{plain}\n" unless marked || hint

    k = key(irep, insn)
    if marked
      return "#{indent}{ if (#{cond}) { bc2cpp_br_t(); goto #{target}; } bc2cpp_br_n(); } /* #{MARK} #{k} */\n"
    end

    wrapped = hint[:side] == :taken ? "mrb_likely(#{cond})" : "mrb_unlikely(#{cond})"
    text = if !hint[:cold]
             "if (#{wrapped}) goto #{target};"
           elsif hint[:side] == :taken
             # The fall-through never ran: an empty cold else arm marks that edge.
             "if (#{wrapped}) goto #{target}; else { #{BranchHints.cold_arm.strip} }"
           else
             "if (#{wrapped}) { #{BranchHints.cold_arm}goto #{target}; }"
           end
    "#{indent}#{text} /* BRANCH_PROFILE #{k} */\n"
  end
end
