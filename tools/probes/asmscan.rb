# frozen_string_literal: true
# Scans compiler-emitted x86-64 asm (AT&T syntax: gcc, clang, QBE) for the two code forms the probes found to cost time on
# this machine (docs/notes/probes.md), so that "the compiler misses the faster form" becomes a count and not a guess:
#
#   f1  an associative chain: n consecutive `op src, %dst` of one opcode (xor/add/and/or/imul), each src a register or memory
#       operand, nothing else touching %dst in between. A tree over the same sources has depth ceil(log2(n+1)); the chain has n.
#   x1  a merging destination: cvtsi2sd/cvtss2sd/cvtsd2ss/sqrtsd/roundsd... write only the low lane and read the rest of the
#       destination, so the instruction depends on whatever wrote that register last. Fine after a zeroing idiom or a full-register
#       move, a (possibly loop-carried) false dependence otherwise.
#
# A finding is a candidate, not a loss: whether it costs cycles depends on whether it lies on the critical path (that is what the
# f1 and x1 probes measure). The scan is per basic block (a label, jump, call or ret ends one).
module AsmScan
  Insn = Struct.new(:op, :args, :text, :line)
  Finding = Struct.new(:kind, :func, :line, :text, :detail)

  CHAIN_OPS = /\A(p?xor|p?and|p?or|add|imul|padd[bwdq]|xorp[sd]|andp[sd]|orp[sd])[bwlq]?\z/
  MERGE_OPS = /\A(cvtsi2s[sd][lq]?|cvtss2sd|cvtsd2ss|sqrts[sd]|rcpss|rsqrtss|rounds[sd])\z/
  ZERO_OPS  = /\A(p?xor|xorp[sd]|pxor)\z/
  FULL_MOVE = /\A(movap[sd]|movdq[au]|movup[sd]|movq|movd|movaps)\z/
  BREAKS    = /\A(j\w+|call\w*|ret\w*|jmp\w*|loop\w*)\z/

  def self.split_args(s)
    out = []; depth = 0; cur = +""
    s.each_char do |c|
      depth += 1 if c == "("
      depth -= 1 if c == ")"
      if c == "," && depth.zero? then out << cur.strip; cur = +"" else cur << c end
    end
    out << cur.strip unless cur.strip.empty?
    out
  end

  # [ [funcname, [ [Insn...] per basic block ]] ]
  def self.parse(text)
    funcs = []; name = "?"; blocks = [[]]
    flush = -> { funcs << [name, blocks.reject(&:empty?)] unless blocks.all?(&:empty?) }
    text.each_line.with_index(1) do |raw, no|
      l = raw.sub(/#.*$/, "").strip
      next if l.empty?
      if l =~ /\A([\w.$@]+):\z/
        lab = Regexp.last_match(1)
        if lab.start_with?(".L", "L", ".") || lab =~ /\A\d+\z/
          blocks << []
        else
          flush.call; name = lab; blocks = [[]]
        end
        next
      end
      next if l.start_with?(".") # directive
      op, rest = l.split(/\s+/, 2)
      insn = Insn.new(op.downcase, split_args(rest.to_s), l, no)
      blocks.last << insn
      blocks << [] if insn.op =~ BREAKS
    end
    flush.call
    funcs
  end

  # `objdump -d --no-show-raw-insn` output (AT&T): what any compiler's object gives, QBE's included. A function starts at
  # `addr <name>:`, a basic block at each branch target (the addresses are in the jump operands) and after each jump.
  def self.parse_objdump(text)
    targets = {}
    text.scan(/^\s*[0-9a-f]+:\s+(?:j\w+|loop\w*)\s+([0-9a-f]+)\s/) { |m| targets[m[0].to_i(16)] = true }
    funcs = []; name = "?"; blocks = [[]]
    flush = -> { funcs << [name, blocks.reject(&:empty?)] unless blocks.all?(&:empty?) }
    text.each_line.with_index(1) do |raw, no|
      raw = raw.chomp
      if raw =~ /\A[0-9a-f]+ <(.+)>:\s*\z/
        flush.call; name = Regexp.last_match(1); blocks = [[]]
        next
      end
      next unless raw =~ /\A\s*([0-9a-f]+):\t(.+)\z/
      addr = Regexp.last_match(1).to_i(16)
      l = Regexp.last_match(2).sub(/#.*$/, "").sub(/\s+<[^>]*>\s*\z/, "").strip
      next if l.empty?
      blocks << [] if targets[addr]
      op, rest = l.split(/\s+/, 2)
      insn = Insn.new(op.downcase, split_args(rest.to_s), l, no)
      blocks.last << insn
      blocks << [] if insn.op =~ BREAKS
    end
    flush.call
    funcs
  end

  def self.reg(a) = a[/\A%(\w+)\z/, 1]
  def self.mentions(insn, r) = insn.args.any? { |a| a =~ /(?<![\w])%#{r}(?!\w)/ }

  def self.scan_chains(func, block, min)
    out = []
    chains = {} # reg => [op, count, first insn]
    finish = lambda do |r|
      c = chains.delete(r) or next
      next if c[1] < min
      depth = Math.log2(c[1] + 1).ceil
      out << Finding.new(:chain, func, c[2].line, c[2].text, "#{c[1]} x #{c[0]} into %#{r}: a chain of #{c[1]}, a tree has depth #{depth}")
    end
    block.each do |i|
      if i.op =~ CHAIN_OPS && i.args.size == 2 && (d = reg(i.args[1])) && i.args[0] !~ /\A\$/
        base = i.op.sub(/[bwlq]\z/, "")
        base = i.op if i.op =~ /\Apadd[bwdq]\z/ # the width is part of the vector opcode
        src = reg(i.args[0])
        chains.keys.each { |r| finish.call(r) if r != d && mentions(i, r) }
        if src == d then finish.call(d); next end
        if chains[d] && chains[d][0] == base
          chains[d][1] += 1
        else
          finish.call(d)
          chains[d] = [base, 1, i]
        end
      else
        chains.keys.each { |r| finish.call(r) if mentions(i, r) }
      end
    end
    chains.keys.each { |r| finish.call(r) }
    out
  end

  def self.scan_merges(func, block)
    out = []
    block.each_with_index do |i, k|
      next unless i.op =~ MERGE_OPS && i.args.size == 2
      dst = reg(i.args[1]) or next
      next if reg(i.args[0]) == dst # reads its own result anyway: a true dependence
      w = block[0...k].reverse.find { |j| j.args.size >= 1 && reg(j.args.last) == dst }
      state, why =
        if w.nil? then [:open, "no writer in the block: the last writer is outside it (a loop-carried false dependence if it is slow)"]
        elsif w.op =~ ZERO_OPS && w.args.size == 2 && reg(w.args[0]) == dst then [:zeroed, "zeroed by #{w.op}"]
        elsif w.op =~ FULL_MOVE then [:renamed, "full-register write by #{w.op}"]
        else [:chained, "last written by `#{w.text}`"]
        end
      out << Finding.new(:merge, func, i.line, i.text, "#{state}: #{why}")
    end
    out
  end

  def self.scan(text, min_chain: 4, objdump: false)
    findings = []; n_merge = 0
    (objdump ? parse_objdump(text) : parse(text)).each do |func, blocks|
      blocks.each do |b|
        findings.concat(scan_chains(func, b, min_chain))
        m = scan_merges(func, b)
        n_merge += m.size
        findings.concat(m)
      end
    end
    [findings, n_merge]
  end

  def self.summarize(findings)
    chains = findings.select { |f| f.kind == :chain }
    merges = findings.select { |f| f.kind == :merge }
    by = merges.group_by { |f| f.detail[/\A\w+/] }
    { chains: chains.size, merges: merges.size, open: (by["open"] || []).size, chained: (by["chained"] || []).size,
      zeroed: (by["zeroed"] || []).size, renamed: (by["renamed"] || []).size }
  end
end
