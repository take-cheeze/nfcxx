# frozen_string_literal: true

# A timing model of the AIE2P core (the NPU's compute tile), for scheduling its code without AMD's compiler.
#
# The core runs one instruction word a cycle. A word holds up to six operations, one per slot, and nothing interlocks:
# an operation reads and writes its operands a fixed number of cycles after its word is issued, whatever came before.
# The tables (xdna_isa/aie2p.json, made by xdna_isa/extract.rb from the compiler's open TableGen files) give for every
# operation its slot, the cycle of each operand, the units it holds in which cycles and when it touches memory.
#
#   op = XdnaIsa.op("vmac.f dm0, dm0, x2, x0, r3")     an operation, from the disassembler's text
#   XdnaIsa.gap(a, b)                                    how many cycles b must be issued after a, when b follows a in
#                                                        the program (may be 0 or negative), by registers and memory
#   XdnaIsa.clash(a, b, dt)                              the unit both hold, with b issued dt cycles after a
#   XdnaIsa.format(slots)                                the smallest word for these slots, or nil
#   XdnaIsa::Program.new(text).check                     a disassembled program against all of it (docs/notes/uop-xdna-isa.md)
require "json"
require "set"

module XdnaIsa
  T = JSON.parse(File.read(File.join(__dir__, "xdna_isa", "aie2p.json")))
  REGS = T["regs"]
  PRINTED = T["printed"]
  CLASSES = T["classes"].transform_values do |ms|
    ms.to_h { |r| [PRINTED[r] || r, r] } # as printed -> the register
  end
  ITINS = T["itins"]
  FORMATS = T["formats"].map { |n, size, slots| [n, size, slots.sort] }.sort_by { |_, size, slots| [size, slots.size] }
  DELAY = 5            # words after a jump, call or return that still run
  LOCK_STALL = 1       # a lock stalls the core in this cycle after its issue (the compiler's CoreStallCycle, from 0)
  LOCK_RESUME = 7      # and lets it go on in this one
  LOOP_SETUP = 7       # words of 16 bytes between the last write of ls/le/lc and the loop's last word

  Operand = Struct.new(:name, :reg, :cyc, :byp, :def)

  # One operation: the instruction, the registers of its operands, and its timing after the choice by operand.
  class Op
    attr_reader :inst, :ops, :itin, :imm, :text

    def initialize(inst, regs, imm, text)
      @inst = inst
      @text = text
      @imm = imm
      explicit = inst["outs"] + inst["ins"]
      alt = (inst["alts"] || []).find { |cond, _| cond.all? { |ix, c| (r = regs[explicit[ix][0]]) && CLASSES[c].value?(r) } }
      @itin = ITINS[alt ? alt[1] : inst["itin"]] if alt || inst["itin"]
      names = explicit.map(&:first) + (inst["defs"] || []) + (inst["uses"] || [])
      nout = inst["outs"].size
      ndef = (inst["defs"] || []).size
      @ops = names.each_with_index.map do |n, i|
        reg = i < explicit.size ? regs[n] : n
        is_def = i < nout || (i >= explicit.size && i < explicit.size + ndef)
        Operand.new(n, reg, @itin && @itin["cyc"][i], @itin && @itin["byp"] && @itin["byp"][i] != "NoBypass" ? @itin["byp"][i] : nil,
                    is_def)
      end
    end

    def name = inst["n"]
    def slot = inst["slot"]
    def mnemonic = inst["asm"][/\A[^\t]*/]
    def flag?(f) = (inst["f"] || []).include?(f)
    def nop? = flag?("nop")
    def res = itin ? itin["res"] : []
    def mem = itin && itin["mem"]
    def regs = ops.select(&:reg)
    def lock? = res.any? { |u, *| u == "LCKREQ" }
    def to_s = text
  end

  # The patterns of the disassembler's text, by mnemonic.
  PATTERNS = T["insts"].group_by { |i| i["asm"][/\A[^\t]*/] }.transform_values do |list|
    list.map do |i|
      args = i["asm"].sub(/\A[^\t]*\t?/, "")
      names = []
      re = args.split(/(\$\w+)/).map do |part|
        if part.start_with?("$")
          names << part[1..]
          "(\\S+?)"
        else
          Regexp.escape(part).gsub(/(\\ )+/, "\\s*").gsub(",", "\\s*,")
        end
      end.join
      [i, /\A\s*#{re}\s*\z/, names]
    end
  end

  def self.tied(inst)
    (inst["tied"] || "").split(",").to_h { |c| c.delete("$ ").split("=") }
  end

  # The operation of a text like "vlda bmll0, [p0], #0x40". Several instructions may print alike; they must then agree
  # in slot and timing, which is all the model looks at.
  def self.op(text)
    text = text.strip
    mn, rest = text.split(/\s+/, 2)
    found = (PATTERNS[mn] or raise ArgumentError, "no instruction #{mn}").filter_map do |inst, re, names|
      m = re.match(rest.to_s) or next
      kinds = (inst["outs"] + inst["ins"]).to_h { |n, c| [n, c] }
      regs = {}
      imm = {}
      ok = names.each_with_index.all? do |n, k|
        v = m[k + 1]
        if (c = kinds[n])
          regs[n] = CLASSES[c][v.downcase]
        else
          imm[n] = Integer(v, exception: false)
        end
      end
      next unless ok
      tied(inst).each { |a, b| regs[a] ||= regs[b] }
      Op.new(inst, regs, imm, text)
    end
    raise ArgumentError, "cannot read #{text.inspect}" if found.empty?
    same = found.map { |o| [o.slot, o.itin, o.ops.map { |x| [x.reg, x.def] }] }.uniq
    raise ArgumentError, "#{text.inspect} is #{found.map(&:name).join(' or ')}, of different timing" if same.size > 1
    found.first
  end

  def self.format(slots)
    s = slots.sort
    return nil unless s.uniq.size == s.size
    FORMATS.find { |_, _, fs| (s - fs).empty? }
  end

  def self.overlap?(a, b) = REGS.fetch(a).intersect?(REGS.fetch(b))

  # Cycles that b must be issued after a, when the program has a before b (nil: they do not depend on each other).
  # A register is written at the end of its def cycle; a read sees what was written in earlier cycles, and with a
  # bypass on both sides what is written in the same one.
  def self.gap(a, b)
    best = nil
    a.regs.each do |x|
      b.regs.each do |y|
        next unless (x.def || y.def) && overlap?(x.reg, y.reg)
        byp = ->(d, u) { d.byp && d.byp == u.byp ? 1 : 0 }
        need = if x.def && y.def then x.cyc - y.cyc + 1          # the later write must land later
               elsif x.def then x.cyc - byp.(x, y) - y.cyc + 1  # b reads what a wrote
               else x.cyc - (y.cyc - byp.(y, x))                 # a reads before b overwrites
               end
        best = need if best.nil? || need > best
      end
    end
    if a.mem && b.mem && (a.flag?("store") || b.flag?("store"))
      need = a.mem[1] - b.mem[0] + 1
      best = need if best.nil? || need > best
    end
    if a.mem && b.lock? then best = [best, a.mem[1] - LOCK_STALL + 1].compact.max end
    if a.lock? && b.mem then best = [best, LOCK_RESUME - b.mem[0] + 1].compact.max end
    best
  end

  # The unit that a and b both hold in one cycle, with b issued dt cycles after a. Two weak holds (kind 1) may share.
  def self.clash(a, b, dt)
    a.res.each do |u, s, n, k|
      b.res.each do |v, s2, n2, k2|
        next unless u == v && !(k == 1 && k2 == 1)
        return u if s < dt + s2 + n2 && dt + s2 < s + n
      end
    end
    nil
  end

  Word = Struct.new(:addr, :size, :ops, :label, :line)

  # A disassembled program (llvm-objdump -d --no-show-raw-insn of a linked core program), checked against the model.
  class Program
    attr_reader :words, :issues, :stats

    WINDOW = 14 # cycles that two operations can be apart and still meet

    def initialize(text)
      @words = text.is_a?(Array) ? text : Program.read(text)
      @at = @words.each_with_index.to_h { |w, i| [w.addr, i] }
      @issues = []
      @stats = Hash.new(0)
      link
    end

    # The words of a disassembly. Zero bytes are words too (16-bit nops): dump with -z, or cycles go missing.
    def self.read(text)
      words = []
      label = nil
      text.each_line.with_index(1) do |l, no|
        if l =~ /\A\h+ <(.+)>:/
          label = $1
        elsif l =~ /\A\s*(\h+):\s+(.*\S)\s*\z/
          addr = $1.to_i(16)
          ops = $2.split(";").map { |s| XdnaIsa.op(s) }
          words.last.size ||= addr - words.last.addr if words.last && addr > words.last.addr
          words << Word.new(addr, nil, ops, label, no)
          label = nil
        elsif l =~ /\A\s+\.\.\.\s*\z/
          raise ArgumentError, "line #{no}: the disassembly leaves zero words out (use llvm-objdump -z)"
        end
      end
      words
    end

    def issue(word, msg) = @issues << format("%x: %s", word.addr, msg)

    # Where control goes after each word. A jump takes effect after its DELAY words; a hardware loop goes from the word
    # at le back to ls. Calls go into the callee, and a return ends the path.
    def link
      @succ = @words.each_index.map { |i| i + 1 < @words.size ? [i + 1] : [] }
      loops = []
      ls = nil
      @words.each_with_index do |w, i|
        w.ops.each do |o|
          if o.flag?("delay")
            j = i + DELAY
            next issue(w, "#{o}: its delay slots run off the end") unless j < @words.size
            to = o.imm.values.compact.first
            dest = to && @at[to]
            issue(w, "#{o}: no word at the target") if to && !dest
            issue(w, "#{o}: the target is not on a 16-byte boundary") if to && to % 16 != 0
            back = @words[j + 1]
            # the compiler puts return addresses on 16 bytes; the start-up code's call, which never returns, is not
            @stats[:unaligned_returns] += 1 if o.mnemonic == "jl" && back && back.addr % 16 != 0
            @stats[:calls] += 1 if o.mnemonic == "jl"
            cond = %w[jz jnz jnzd].include?(o.mnemonic)
            @succ[j] = [(dest if dest), (j + 1 if cond && j + 1 < @words.size)].compact
            (i + 1..j).each do |k|
              bad = @words[k].ops.find { |x| x.flag?("delay") }
              issue(@words[k], "#{bad} in a delay slot of #{o}") if bad
            end
          elsif o.mnemonic == "movxm" && o.ops[0].reg == "ls" then ls = o.imm["i"]
          elsif o.mnemonic == "movxm" && o.ops[0].reg == "le" then loops << [ls, o.imm["i"], w, i]
          end
        end
      end
      loops.each do |from, to, w, i|
        a, b = @at[from], @at[to]
        next issue(w, "loop #{from&.to_s(16)}..#{to.to_s(16)}: no such words") unless a && b
        @succ[b] |= [a]
        issue(w, "loop end #{to.to_s(16)} is not a whole 16-byte word") unless (to % 16).zero? && @words[b].size == 16
        setup = (i + 1...b).sum { |k| @words[k].size } + w.size
        @stats[:loops] += 1
        issue(w, "loop end is #{setup} bytes after the setup, less than #{LOOP_SETUP * 16}") if b > i && setup < LOOP_SETUP * 16
      end
    end

    def check
      @words.each { |w| check_word(w) }
      @words.each_index { |i| walk(i, i, 0, [i]) }
      self
    end

    def check_word(w)
      slots = w.ops.map(&:slot)
      f = XdnaIsa.format(slots)
      return issue(w, "no format for #{slots.join('+')}") unless f
      @stats[:words] += 1
      @stats[:ops] += w.ops.count { |o| !o.nop? }
      # the disassembler prints the slots of the word that was chosen, nops included
      exact = FORMATS.find { |_, _, fs| fs == slots.sort }
      issue(w, "#{slots.join('+')} in #{w.size} bytes") if w.size && !(exact && exact[1] == w.size)
      w.ops.combination(2) { |a, b| pair(w, a, w, b, 0) }
    end

    # Every word within WINDOW cycles after word i, on every path.
    def walk(i, j, dt, path)
      return if dt >= WINDOW
      @succ[j].each do |k|
        @words[i].ops.each { |a| @words[k].ops.each { |b| pair(@words[i], a, @words[k], b, dt + 1) } }
        walk(i, k, dt + 1, path)
      end
    end

    # a at cycle 0, b at cycle dt >= 0 on one path.
    def pair(wa, a, wb, b, dt)
      if (u = XdnaIsa.clash(a, b, dt))
        issue(wa, "#{a} and #{b} (#{dt} later) both hold #{u}")
      elsif (dt.positive? && XdnaIsa.clash(a, b, dt - 1)) || XdnaIsa.clash(a, b, dt + 1)
        @stats[:one_cycle_from_a_clash] += 1
      end
      [[a, b, dt], [b, a, -dt]].each do |x, y, d| # x writes, y reads, y issued d after x
        x.regs.each do |w|
          next unless w.def
          y.regs.each do |r|
            next unless XdnaIsa.overlap?(w.reg, r.reg)
            if r.def
              @stats[:same_cycle_writes] += 1 if d + r.cyc == w.cyc && !(x.equal?(y) && w.equal?(r)) && d >= 0 && (d.positive? || !x.equal?(y))
              next
            end
            slack = d + r.cyc - w.cyc - 1 + (w.byp && w.byp == r.byp ? 1 : 0)
            next if d.negative? && slack.negative? # an earlier read of the old value, far from the write
            key = slack.negative? ? :reads_before_write : :reads_after_write
            (@slack ||= Hash.new { |h, kk| h[kk] = Hash.new(0) })[[x.mnemonic, key]][slack] += 1
          end
        end
      end
      return unless dt.positive? || !a.equal?(b)
      if a.mem && b.lock? && dt < a.mem[1] - LOCK_STALL + 1 then @stats[:lock_near_memory] += 1 end
      if a.lock? && b.mem && dt < LOCK_RESUME - b.mem[0] + 1 then @stats[:memory_near_lock] += 1 end
    end

    # For every writing mnemonic: how soon after its write lands the nearest reads come (slack 0: in the next cycle),
    # and how many reads fall in the cycles just before it lands (those see the old value).
    def slack = @slack || {}
  end
end
