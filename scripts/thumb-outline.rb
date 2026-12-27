#!/usr/bin/env ruby
# frozen_string_literal: true

# An outliner for the Thumb-2 assembly GCC writes (arm-none-eabi-gcc -S), which has no outliner of its own.
# Instruction sequences that repeat are moved into one local function each. The repeats are found with a suffix
# array and its LCP intervals (the structure of llvm/llvm-project#256553), not a suffix tree.
#
#   ruby scripts/thumb-outline.rb [--cc="arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb ..."] [--stats] -o OUT.s IN.s
#
# A sequence is replaced in one of three ways. Its first way applies when its last instruction leaves the function
# (pop {..., pc}, bx, a tail b): each place becomes "b.w OUTLINED", which touches no register and no stack. The other
# two put "bl OUTLINED" at each place, so they need lr to be dead there (a liveness pass over the function), and the
# sequence may not move sp: a sequence that ends in a call becomes "bl OUTLINED" with the call turned into a jump at
# the end of OUTLINED (the callee returns to the place), and any other ends in "bx lr". Anything not known to be safe
# (an IT block, a branch, a label, a literal, a mention of lr or pc, inline asm, a directive) ends a sequence.

require "optparse"
require "tempfile"

module ThumbOutline
  Insn = Struct.new(:line, :mnem, :base, :ops, :in_it, :text, :size, :lr_live, keyword_init: true)

  CONDS = "eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al"
  PLAIN = %w[mov movw movt mvn add addw sub subw rsb adc sbc and orr eor bic orn lsl lsr asr ror mul mla mls umull
             smull umlal smlal udiv sdiv neg cmp cmn tst teq ubfx sbfx bfi bfc uxtb uxth sxtb sxth uxtab uxtah
             sxtab sxtah rev rev16 revsh clz ssat usat ldr ldrb ldrh ldrsb ldrsh ldrd str strb strh strd ldm ldmia
             ldmdb stm stmia stmdb push pop vldr vstr vmov vadd vsub vmul vdiv vneg vabs vsqrt vcmp vcmpe vcvt
             vcvtr vmrs vldmia vstmia vpush vpop].freeze

  module_function

  # The suffix array of an Array of Integers, by prefix doubling.
  def suffix_array(str)
    n = str.size
    sa = (0...n).to_a
    rank = str.dup
    k = 1
    base = [n, (str.max || 0) + 1].max + 2
    loop do
      key = Array.new(n) { |i| rank[i] * base + (i + k < n ? rank[i + k] + 1 : 0) }
      sa.sort_by! { |i| key[i] }
      next_rank = Array.new(n, 0)
      r = 0
      1.upto(n - 1) do |j|
        r += 1 if key[sa[j]] != key[sa[j - 1]]
        next_rank[sa[j]] = r
      end
      rank = next_rank
      break if r == n - 1 || n < 2
      k *= 2
    end
    sa
  end

  # lcp[j] is the length of the common prefix of the suffixes sa[j - 1] and sa[j] (Kasai).
  def lcp_array(str, sa)
    n = str.size
    rank = Array.new(n)
    sa.each_with_index { |s, j| rank[s] = j }
    lcp = Array.new(n, 0)
    h = 0
    n.times do |i|
      if rank[i].zero?
        h = 0
        next
      end
      j = sa[rank[i] - 1]
      h += 1 while i + h < n && j + h < n && str[i + h] == str[j + h]
      lcp[rank[i]] = h
      h -= 1 if h.positive?
    end
    lcp
  end

  # Yields (length, ascending starts) for each LCP interval: each substring that occurs at least twice and is not
  # always followed by the same symbol.
  def each_repeat(str)
    return if str.size < 2

    sa = suffix_array(str)
    lcp = lcp_array(str, sa)
    stack = [[0, 0]] # [length, first index in sa]
    1.upto(str.size) do |j|
      cur = j < str.size ? lcp[j] : 0
      left = j - 1
      while cur < stack.last[0]
        len, left = stack.pop
        yield len, sa[left...j].sort
      end
      stack << [cur, left] if cur > stack.last[0]
    end
  end

  def parse_insn(line, text, in_it)
    mnem, ops = text.strip.split(/\s+/, 2)
    ops = ops.to_s.sub(/\s*@.*\z/, "").strip
    base = mnem.sub(/\.(w|n)\z/, "").sub(/(\.(f16|f32|f64|s8|s16|s32|u8|u16|u32))+\z/, "")
    base = base.sub(/(#{CONDS})\z/, "") if in_it && base !~ /\A(#{PLAIN.join("|")})s?\z/
    Insn.new(line: line, mnem: mnem, base: base, ops: ops, in_it: in_it, text: "#{mnem} #{ops}".strip)
  end

  def plain?(insn)
    base = PLAIN.include?(insn.base) ? insn.base : insn.base.sub(/s\z/, "")
    return false if insn.in_it || !PLAIN.include?(base)
    return false if insn.ops =~ /\b(pc|lr|r14|r15)\b/ || insn.ops.include?(".L")

    # a load without a bracket is a literal load, relative to pc
    !(base.start_with?("ldr", "vldr") && !insn.ops.include?("["))
  end

  def moves_sp?(insn)
    return true if %w[push pop vpush vpop].include?(insn.base)
    return true if insn.ops =~ /\A(sp|r13)\b/ && !insn.base.start_with?("str", "cmp", "cmn", "tst")

    !!(insn.ops =~ /\bsp!|\[sp[^\]]*\]!|\[sp\],/)
  end

  def call?(insn)
    return false if insn.in_it

    (insn.base == "bl" && !insn.ops.start_with?(".")) || (insn.base == "blx" && insn.ops =~ /\Ar([0-9]|1[0-2])\z/)
  end

  def exit?(insn)
    return false if insn.in_it

    case insn.base
    when "pop", "ldmia", "ldm" then insn.ops =~ /\bpc\b/ && (insn.base == "pop" || insn.ops.start_with?("sp!"))
    when "ldr" then !!(insn.ops =~ /\Apc, \[sp\], #\d+\z/)
    when "bx" then !!(insn.ops =~ /\A(lr|ip|r[0-9]|r1[0-2])\z/)
    when "b" then !insn.ops.start_with?(".")
    else false
    end
  end

  # Sets lr_live on each instruction of one function: whether lr is read on some path from it before it is written.
  def lr_liveness(insns, labels)
    n = insns.size
    all = labels.values.uniq
    succ = Array.new(n)
    use = Array.new(n, false)
    kill = Array.new(n, false)
    insns.each_with_index do |insn, i|
      nxt = i + 1 < n ? [i + 1] : []
      s = nxt
      ops = insn.ops
      lr = !!(ops =~ /\b(lr|r14)\b/)
      pc = !!(ops =~ /\b(pc|r15)\b/)
      case insn.base
      when "b", "cbz", "cbnz", /\Ab(#{CONDS})\z/
        target = ops.split(/,\s*/).last
        jump = labels[target]
        if jump
          s = insn.base == "b" ? [jump] : [jump] + nxt
        else
          use[i] = true # a tail call passes lr on
          s = insn.base == "b" ? [] : nxt
        end
      when "bl", "blx" then kill[i] = true
      when "bx"
        use[i] = true
        s = []
      when "tbb", "tbh"
        s = all
      else
        if pc && insn.base !~ /\A(ldr|vldr)/ && !%w[pop ldm ldmia].include?(insn.base)
          use[i] = true
          s = all + nxt
        elsif pc && (%w[pop ldm ldmia].include?(insn.base) || ops =~ /\Apc, \[sp\]/)
          s = []
        elsif ops =~ /\Apc,/
          use[i] = true
          s = all
        end
        if lr
          if (%w[pop ldm ldmia].include?(insn.base) && ops !~ /\A(lr|r14)\b/) || ops =~ /\Alr, (?!.*\blr\b)/ && insn.base =~ /\A(ldr|mov|movw)\z/
            kill[i] = true
          else
            use[i] = true
          end
        end
      end
      # a conditional instruction may be skipped
      if insn.in_it
        s |= nxt
        kill[i] = false
      end
      succ[i] = s
    end

    live = Array.new(n, false)
    changed = true
    while changed
      changed = false
      (n - 1).downto(0) do |i|
        v = use[i] || (!kill[i] && succ[i].any? { |j| live[j] })
        next if v == live[i]

        live[i] = v
        changed = true
      end
    end
    insns.each_with_index { |insn, i| insn.lr_live = live[i] }
  end

  # The functions of the file, each a list of items: an Insn, or nil where a sequence must end.
  def parse(lines)
    funcs = []
    name = nil
    pending = nil
    items = insns = labels = nil
    it_left = 0
    asm = false
    lines.each_with_index do |raw, ln|
      line = raw.chomp
      if line =~ /\A\s*\.type\s+([^,\s]+),\s*%function/
        pending = Regexp.last_match(1)
      elsif pending && line.start_with?("#{pending}:")
        name = pending
        pending = nil
        items = []
        insns = []
        labels = {}
        it_left = 0
      elsif name && line =~ /\A\s*\.size\s+#{Regexp.escape(name)},/
        lr_liveness(insns, labels)
        funcs << items
        name = nil
      elsif name
        if line =~ /\A\s*(#|@)\s*APP\b/
          asm = true
          items << nil
        elsif line =~ /\A\s*(#|@)\s*NO_APP\b/
          asm = false
        elsif asm
          # inline asm may read lr, or anything
          insns << Insn.new(line: ln, mnem: "bx", base: "bx", ops: "lr", in_it: false, text: "asm")
        elsif line =~ /\A([A-Za-z_.$][\w.$]*):/
          labels[Regexp.last_match(1)] = insns.size
          items << nil
        elsif line =~ /\A\s+[a-z]/
          insn = parse_insn(ln, line, it_left.positive?)
          it_left -= 1 if it_left.positive?
          if insn.mnem =~ /\Ai(t[te]{0,3})\z/
            it_left = Regexp.last_match(1).size
            insn.in_it = true
            insn.base = "it"
          end
          insns << insn
          items << insn
        elsif line !~ /\A\s*(\.loc\s|@|\z)/
          items << nil
        end
      end
    end
    funcs
  end

  # The byte size of each instruction, from the assembler: a symbol before and after each one.
  def sizes(lines, insns, cc)
    at = insns.to_h { |i| [i.line, true] }
    Tempfile.create(["sizes", ".s"]) do |src|
      lines.each_with_index do |l, ln|
        src.write("__sz#{ln}:\n") if at[ln]
        src.write(l)
        src.write("__se#{ln}:\n") if at[ln]
      end
      src.close
      obj = "#{src.path}.o"
      begin
        system(*cc, "-c", "-o", obj, src.path, exception: true)
        nm = cc.first.sub(/g?cc(-[\d.]+)?\z/, "nm")
        sym = {}
        IO.popen([nm, obj]) { |io| io.each_line { |l| sym[$2 + $3] = $1.to_i(16) if l =~ /\A(\h+) \S __s([ze])(\d+)$/ } }
        insns.each { |i| i.size = sym.fetch("e#{i.line}") - sym.fetch("z#{i.line}") }
      ensure
        File.delete(obj) if File.exist?(obj)
      end
    end
  end

  Cand = Struct.new(:len, :starts, :kind, :body)

  # Candidates over one symbol string. seq[i] is the instruction at i or nil; with sp_ok false an instruction that
  # moves sp ends a sequence, and with it true only sequences that leave the function are kept.
  def candidates(seq, sp_ok, ids)
    str = []
    pos = [] # str index -> seq index
    unique = -1
    seq.each_with_index do |insn, i|
      usable = insn && (exit?(insn) || call?(insn) || plain?(insn) && (sp_ok || !moves_sp?(insn)))
      if usable
        str << (ids[insn.text] ||= ids.size)
        pos << i
        next unless exit?(insn) || call?(insn)
      end
      str << (unique -= 1)
      pos << nil
    end
    # the unique symbols after the ordinary ones, so the ranks stay non-negative
    top = ids.size
    str.map! { |c| c.negative? ? top - c : c }
    each_repeat(str) do |len, starts|
      body = seq[pos[starts[0]], len]
      kind = exit?(body.last) ? :exit : call?(body.last) ? :call : :plain
      next if sp_ok && kind != :exit

      at = starts.map { |s| pos[s] }
      at.reject! { |s| seq[s].lr_live } unless kind == :exit
      yield Cand.new(len, at, kind, body) if at.size > 1
    end
  end

  # The bytes saved by putting the sequence out of line at n places.
  def saving(cand, n)
    bytes = cand.body.sum(&:size)
    out = bytes + (cand.kind == :plain ? 2 : 0)
    n * (bytes - 4) - out
  end

  def free_starts(cand, used)
    last_end = -1
    cand.starts.select do |s|
      next false if s < last_end || (s...(s + cand.len)).any? { |i| used[i] }

      last_end = s + cand.len
      true
    end
  end

  # Rewrites the lines of one assembly file. Returns [lines, stats].
  def outline(lines, cc:, prefix: "__thumb_outlined")
    funcs = parse(lines)
    seq = []
    funcs.each do |items|
      seq.concat(items)
      seq << nil
    end
    insns = seq.compact
    stats = { functions: 0, places: 0, bytes: 0 }
    return [lines, stats] if insns.size < 2

    sizes(lines, insns, cc)
    ids = {}
    cands = []
    [false, true].each { |sp_ok| candidates(seq, sp_ok, ids) { |c| cands << c if saving(c, c.starts.size).positive? } }
    # the largest saving first; ties by first place, so the output does not depend on the order of the repeats
    cands.sort_by! { |c| [-saving(c, c.starts.size), c.starts[0], c.len] }

    used = Array.new(seq.size, false)
    drop = {}
    replace = {}
    tail = []
    cands.each do |c|
      starts = free_starts(c, used)
      gain = saving(c, starts.size)
      next unless starts.size > 1 && gain.positive?

      name = "#{prefix}_#{stats[:functions]}"
      starts.each do |s|
        c.len.times { |k| used[s + k] = true }
        span = seq[s, c.len]
        replace[span[0].line] = "\t#{c.kind == :exit ? "b.w" : "bl"}\t#{name}\n"
        (span[0].line + 1).upto(span[-1].line) { |ln| drop[ln] = true }
      end
      body = c.body.map { |i| "\t#{i.mnem}\t#{i.ops}\n" }
      case c.kind
      when :call
        last = c.body.last
        body[-1] = "\t#{last.base == "bl" ? "b.w" : "bx"}\t#{last.ops}\n"
      when :plain then body << "\tbx\tlr\n"
      end
      tail << "\t.section\t.text.#{name},\"ax\",%progbits\n\t.align\t1\n\t.syntax unified\n\t.thumb\n" \
              "\t.thumb_func\n\t.type\t#{name}, %function\n#{name}:\n#{body.join}\t.size\t#{name}, .-#{name}\n"
      stats[:functions] += 1
      stats[:places] += starts.size
      stats[:bytes] += gain
    end

    out = []
    lines.each_with_index do |l, ln|
      if replace[ln] then out << replace[ln]
      elsif !drop[ln] then out << l
      end
    end
    [out + tail, stats]
  end
end

if __FILE__ == $PROGRAM_NAME
  cc = "arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16"
  out = nil
  show = false
  OptionParser.new do |o|
    o.on("--cc=CMD") { |v| cc = v }
    o.on("-o FILE") { |v| out = v }
    o.on("--stats") { show = true }
  end.parse!
  abort "usage: thumb-outline.rb [--cc=CMD] [--stats] -o OUT.s IN.s" unless out && ARGV.size == 1

  lines, stats = ThumbOutline.outline(File.readlines(ARGV[0]), cc: cc.split)
  File.write(out, lines.join)
  warn "thumb-outline: #{stats[:functions]} functions, #{stats[:places]} places, #{stats[:bytes]} bytes" if show
end
