# frozen_string_literal: true

# A scheduler and register allocator for straight code of the AIE2P core, on the timing model of xdna_isa.rb.
# docs/notes/uop-xdna-isa.md
#
#   r = XdnaSched::Region.new(x: 0..9, dm: 0..4, r: 16..23)     the registers it may use, by kind
#   a, b = r.reg(:dm), r.reg(:dm)                                a virtual register; a[:ll] is a part of it
#   r.op "vlda #{a[:ll]}, [p0, #0x0]", mem: [:in, 0, 64]         operations in program order, in the assembler's syntax;
#   r.op "vadd.f #{b}, #{a}, #{a}, r27"                          a real register's name is that register
#   s = r.schedule                                               the shortest of some tries
#   s.words -> [[text, ..], ..] by cycle; s.check(copies: 2)     replays it: every read must get the value it is meant to
#
# A virtual register is written once (each part of it), so a value is a name. Words are filled from the last one back:
# an operation goes as late as its readers and the units allow, and takes its registers when its value's last reader is
# placed. A register is then taken from the cycle a write lands in to the last read, not from issue to issue: another
# value may be on its way to it before.
require_relative "xdna_isa"

module XdnaSched
  class Error < StandardError; end

  # kind => { part => text of number k }; the whole register is part nil
  NAMES = {
    dm: { nil => ->(k) { "dm#{k}" }, l: ->(k) { "cml#{k}" }, h: ->(k) { "cmh#{k}" }, ll: ->(k) { "bmll#{k}" }, lh: ->(k) { "bmlh#{k}" },
          hl: ->(k) { "bmhl#{k}" }, hh: ->(k) { "bmhh#{k}" } },
    y: { nil => ->(k) { "y#{k}" }, x0: ->(k) { "x#{2 * k}" }, x1: ->(k) { "x#{2 * k + 1}" } },
    x: { nil => ->(k) { "x#{k}" }, wl: ->(k) { "wl#{k}" }, wh: ->(k) { "wh#{k}" } },
    r: { nil => ->(k) { "r#{k}" } },
    l: { nil => ->(k) { "r#{2 * k + 1}:r#{2 * k}" }, lo: ->(k) { "r#{2 * k}" }, hi: ->(k) { "r#{2 * k + 1}" } }
  }.freeze
  TOKEN = /%(dm|y|x|r|l)(\d+)(?:\.(\w+))?/

  def self.leaves(printed) = (@leaves ||= {})[printed] ||= XdnaIsa::REGS.fetch(XdnaIsa::PRINTED.key(printed) || printed)

  Reg = Struct.new(:kind, :id) do
    def to_s = "%#{kind}#{id}"

    def [](part)
      raise Error, "#{kind} has no part #{part}" unless NAMES[kind].key?(part)
      "#{self}.#{part}"
    end
  end

  # One way to do an operation. acc: [virtual register id or nil, leaves (relative, or real), cycle, write?, bypass]
  Form = Struct.new(:text, :slot, :res, :mem, :acc, :allowed)
  Node = Struct.new(:id, :forms, :mem)
  Edge = Struct.new(:from, :to, :gap)

  class Region
    attr_reader :nodes, :regs

    def initialize(pool)
      @pool = pool.transform_values(&:to_a)
      @nodes = []
      @regs = []
    end

    def reg(kind)
      @regs << Reg.new(kind, @regs.size)
      @regs.last
    end

    # texts: the same operation in different slots; mem: [name, offset, size] of what it reads or writes
    def op(*texts, mem: nil)
      forms = texts.map { |t| form(t) }
      raise Error, "#{texts[0]}: which memory?" if forms[0].mem && !mem
      @nodes << Node.new(@nodes.size, forms, mem)
    end

    # ---- what an operation touches and when, for any registers of the right classes
    def form(text)
      mn, rest = text.split(/\s+/, 2)
      pats = XdnaIsa::PATTERNS[mn] or raise Error, "no instruction #{mn}"
      found = pats.filter_map { |inst, re, names| match(text, inst, re, names, rest.to_s) }
      raise Error, "cannot read #{text.inspect}" if found.empty?
      raise Error, "#{text.inspect} is ambiguous" if found.map { |f| [f.slot, f.res, f.mem, f.acc] }.uniq.size > 1
      found[0]
    end

    def match(text, inst, re, names, rest)
      m = re.match(rest) or return
      kinds = (inst["outs"] + inst["ins"]).to_h
      allowed = {}
      names.each_with_index do |n, i|
        cls, v = kinds[n], m[i + 1]
        tok = TOKEN.match(v)
        if tok
          return nil unless cls
          kind, id = tok[1].to_sym, tok[2].to_i
          ok = @pool.fetch(kind) { raise Error, "no registers of kind #{kind}" }.select { |k| XdnaIsa::CLASSES[cls][NAMES[kind][tok[3]&.to_sym][k]] }
          return nil if ok.empty?
          allowed[id] = allowed[id] ? allowed[id] & ok : ok
        elsif cls && !XdnaIsa::CLASSES[cls][v.downcase]
          return nil
        end
      end
      # the timing may depend on the register: keep those that have the first one's
      base = allowed.transform_values(&:first)
      op = concrete(text, base)
      allowed.each { |id, ks| allowed[id] = ks.select { |k| concrete(text, base.merge(id => k)).itin == op.itin } }
      text_of = names.each_with_index.to_h { |n, i| [n, m[i + 1]] }
      XdnaIsa.tied(inst).each { |a, b| text_of[a] ||= text_of[b] }
      acc = op.regs.map do |x|
        tok = TOKEN.match(text_of[x.name] || "")
        if tok
          kind, id = tok[1].to_sym, tok[2].to_i
          whole = XdnaSched.leaves(NAMES[kind][nil][base[id]])
          part = XdnaSched.leaves(NAMES[kind][tok[3]&.to_sym][base[id]])
          [id, rel(kind, base[id], whole, part), x.cyc, x.def, x.byp]
        else
          [nil, XdnaIsa::REGS.fetch(x.reg), x.cyc, x.def, x.byp]
        end
      end
      Form.new(text, op.slot, op.res, op.mem, acc, allowed)
    end

    # the parts of a register by number, the same for every register of the kind
    def rel(kind, k, whole, part)
      names = NAMES[kind].reject { |p, _| p.nil? }.map { |_, f| XdnaSched.leaves(f[k]) }.select { |l| l.size == names_unit(kind) }
      names = [whole] if names.empty?
      names.each_with_index.select { |l, _| (l - part).empty? }.map(&:last)
    end

    def names_unit(kind) = { dm: 1, y: 2, x: 1, r: 1, l: 1 }[kind]

    def self.real(kind, k)
      (@real ||= {})[[kind, k]] ||= begin
        unit = { dm: 1, y: 2, x: 1, r: 1, l: 1 }[kind]
        parts = NAMES[kind].reject { |p, _| p.nil? }.map { |_, f| XdnaSched.leaves(f[k]) }.select { |l| l.size == unit }
        parts.empty? ? [XdnaSched.leaves(NAMES[kind][nil][k])] : parts
      end
    end

    def concrete(text, regs) = XdnaIsa.op(XdnaSched.fill(text, regs))

    # ---- the order that the program needs
    # Registers of the core that are only written (status flags) order nothing.
    def edges
      read = @nodes.flat_map { |n| n.forms[0].acc.reject { |a| a[3] || a[0] }.flat_map { |a| a[1] } }.to_set
      out = Hash.new { |h, k| h[k] = {} }
      need = lambda do |a, b, gap|
        out[a][b] = gap if a != b && (out[a][b].nil? || gap > out[a][b])
      end
      writes = Hash.new { |h, k| h[k] = [] } # leaf -> [[node, cycle, bypass]] of the last writes
      reads = Hash.new { |h, k| h[k] = [] }
      @nodes.each do |n|
        worst = lambda do |list, kind, x|
          list.each do |m, cyc, byp|
            same = byp && byp == x[4] ? 1 : 0
            gap = case kind
                  when :raw then cyc - x[2] + 1 - same
                  when :war then cyc - x[2] + same
                  else cyc - x[2] + 1
                  end
            need[m, n.id, gap]
          end
        end
        n.forms[0].acc.each do |x|
          next if x[3]
          keys(x).each do |k|
            raise Error, "#{n.forms[0].text}: reads what nothing wrote" if x[0] && writes[k].empty?
            worst[writes[k], :raw, x]
            reads[k] << [n.id, x[2], x[4]]
          end
        end
        n.forms[0].acc.each do |x|
          next unless x[3]
          keys(x).each do |k|
            next if !x[0] && !read.include?(k)
            raise Error, "#{n.forms[0].text}: a second write" if x[0] && !writes[k].empty?
            worst[reads[k], :war, x]
            worst[writes[k], :waw, x]
            writes[k] = [[n.id, x[2], x[4]]]
            reads[k] = []
          end
        end
      end
      mems = @nodes.select(&:mem)
      mems.combination(2) do |a, b|
        fa, fb = a.forms[0], b.forms[0]
        next unless store?(a) || store?(b)
        next unless a.mem[0] == b.mem[0] && a.mem[1] < b.mem[1] + b.mem[2] && b.mem[1] < a.mem[1] + a.mem[2]
        need[a.id, b.id, fa.mem[1] - fb.mem[0] + 1]
      end
      out
    end

    def store?(n) = n.forms[0].text.match?(/\Av?st/)
    def keys(x) = x[0] ? x[1].map { |l| [x[0], l] } : x[1]

    # tries: how many orders to try; the best is kept. The same region gives the same schedule.
    def schedule(tries: 60, seed: 1)
      succ = edges
      pred = Hash.new { |h, k| h[k] = {} }
      succ.each { |a, to| to.each { |b, g| pred[b][a] = g } }
      depth = Array.new(@nodes.size, 0)
      order(pred).each { |n| depth[n] = pred[n].map { |p, g| depth[p] + g }.max.to_i.clamp(0, nil) }
      rng = Random.new(seed)
      best = nil
      span = [depth.max.to_i, 1].max.fdiv([@nodes.size, 1].max)
      tries.times do |i|
        mix = [0.0, 0.3, 1.0, 0.6][i % 4]   # how much of the program's own order
        noise = i < 4 ? 0 : [2.0, 6.0, 15.0][i % 3]
        prio = @nodes.map { |n| depth[n.id] * (1 - mix) + n.id * span * mix + (noise.zero? ? 0 : rng.rand * noise) }
        window = [@nodes.size, 120, 40, 15][i / 4 % 4] # how far from the program's order: a near one needs few registers
        eager = [4, 1000, 20, 0, 60][i % 5] # how much sooner what only gives registers back goes
        s = Attempt.new(self, succ, pred, prio, @pool, best && best.length, eager, window).run or next
        best = s if best.nil? || s.length < best.length
      end
      best or raise Error, "no schedule: too few registers"
    end

    def order(pred)
      seen = {}
      out = []
      # program order is an order: every edge goes forward
      @nodes.each { |n| out << n.id unless seen[n.id]; seen[n.id] = true }
      out
    end

    # what no schedule can beat: the longest chain, and the busiest slot
    def bound
      succ = edges
      h = Array.new(@nodes.size, 0)
      @nodes.reverse_each { |n| h[n.id] = succ[n.id].map { |s, g| h[s] + g }.max.to_i.clamp(0, nil) }
      { chain: h.max.to_i + 1, slots: @nodes.select { |n| n.forms.size == 1 }.map { |n| n.forms[0].slot }.tally }
    end
  end

  def self.fill(text, regs)
    text.gsub(TOKEN) { NAMES[$1.to_sym][$3&.to_sym][regs.fetch($2.to_i)] }
  end

  # One pass, from the last cycle (0) back.
  class Attempt
    STUCK = 40 # cycles with nothing placed: the registers are deadlocked

    def initialize(region, succ, pred, prio, pool, limit, eager, window)
      @region, @succ, @pred, @prio, @pool, @limit, @eager, @window =
        region, succ, pred, prio, pool, limit, eager, window
      @nodes = region.nodes
      @at = {}
      @form = {}
      @num = {}          # virtual register -> its number
      @slots = Hash.new { |h, k| h[k] = [] }
      @units = Hash.new { |h, k| h[k] = [] }
      @free = Hash.new(Float::INFINITY)     # real leaf -> the cycle in which its next value lands (nil: taken)
      @bound = {}                           # [virtual register, part] -> the cycle its leaf is taken again
      @defs = Hash.new(0)                   # [virtual register, part] -> writes not placed yet
      @part = Hash.new { |h, k| h[k] = {} }
      @allowed = {}
      @nodes.each do |n|
        n.forms.each { |f| f.allowed.each { |id, ks| @allowed[id] = @allowed[id] ? @allowed[id] & ks : ks } }
        n.forms[0].acc.each { |id, ls, _, d, _| ls.each { |l| @defs[[id, l]] += 1 } if id && d }
      end
      @reads = @nodes.map { |n| n.forms[0].acc.reject { |a| a[3] }.filter_map(&:first).uniq }
      region.regs.each { |r| raise Error, "#{r}: no register suits all its uses" if @allowed[r.id]&.empty? }
    end

    def run
      wait = @nodes.to_h { |n| [n.id, @succ[n.id].size] }
      late = Hash.new(0) # the latest cycle a node may have
      ready = @nodes.select { |n| wait[n.id].zero? }
      t = 0
      idle = 0
      left = @nodes.size - 1 # the last operation not placed
      until ready.empty? && @at.size == @nodes.size
        return if @limit && -t + 1 >= @limit
        placed = false
        ready.sort_by { |n| -(@prio[n.id] + (@reads[n.id].all? { |id| @num[id] } ? @eager : 0)) }.each do |n|
          next if late[n.id] < t || n.id < left - @window || !place(n, t)
          placed = true
          ready.delete(n)
          @pred[n.id].each do |p, g|
            late[p] = [late[p], t - g].min
            ready << @nodes[p] if (wait[p] -= 1).zero?
          end
        end
        left -= 1 while left >= 0 && @at.key?(left)
        idle = placed || ready.any? { |n| late[n.id] < t && n.id >= left - @window } ? 0 : idle + 1
        return if idle > STUCK
        t -= 1
      end
      Schedule.new(@region, @at, @form, @num)
    end

    def place(n, t)
      n.forms.each do |f|
        next unless XdnaIsa.format(@slots[t] + [f.slot])
        next if f.res.any? { |u, s, len, k| (0...len).any? { |i| @units[[u, t + s + i]].any? { |k2| k.zero? || k2.zero? } } }
        got = registers(f, t) or next
        @slots[t] << f.slot
        f.res.each { |u, s, len, k| len.times { |i| @units[[u, t + s + i]] << k } }
        # its results first: what it reads may be in their registers until they land
        old, new = f.acc.select { |id, _, _, d, _| id && d }.partition { |id,| @num[id] }
        old.each { |id, ls, c,| ls.each { |l| landed(id, l, t + c) } }
        got.each { |id, k| take(id, k) }
        new.each { |id, ls, c,| ls.each { |l| landed(id, l, t + c) } }
        @at[n.id] = t
        @form[n.id] = f
        return true
      end
      false
    end

    # numbers for the virtual registers seen first here, or nil. Reads and writes must end before the leaf's next value.
    def registers(f, t)
      ends = Hash.new { |h, k| h[k] = {} } # id -> part -> the last cycle it must hold
      f.acc.each do |id, ls, c, d, byp|
        next unless id
        # a write must land before the next one; a read may share the cycle, unless a bypass could show it the new value
        e = t + c + (d || byp ? 1 : 0)
        ls.each { |l| ends[id][l] = [ends[id][l] || -Float::INFINITY, e].max }
      end
      own = {} # the leaves that this operation's writes give back
      f.acc.each do |id, ls, c, d, _|
        ls.each { |l| Region.real(@region.regs[id].kind, @num[id])[l].each { |x| own[x] = t + c } if @defs[[id, l]] == 1 } if id && d && @num[id]
      end
      new = {}
      ends.each do |id, parts|
        if @num[id]
          return nil if parts.any? { |l, e| e > @bound[[id, l]] }
          next
        end
        all = parts.values.max
        kind = @region.regs[id].kind
        fits = @allowed[id].filter_map do |k|
          real = Region.real(kind, k)
          next if new.any? { |i2, k2| (Region.real(@region.regs[i2].kind, k2).flatten & real.flatten).any? }
          room = real.flatten.map { |l| own[l] || @free[l] }
          next if room.any?(&:nil?) || room.min < all
          [room.min - all, buddy(kind, k), k]
        end
        return nil if fits.empty?
        # what fits closest, and next to a taken one: whole pairs stay free for y
        new[id] = fits.min_by { |slack, b, k| [b, slack.infinite? ? 1000 : slack, k] }[2]
      end
      new
    end

    def buddy(kind, k)
      return 0 unless kind == :x
      Region.real(:x, k ^ 1).flatten.any? { |l| @free[l].nil? } ? 0 : 1
    end

    def take(id, k)
      @num[id] = k
      Region.real(@region.regs[id].kind, k).each_with_index do |ls, l|
        ls.each do |r|
          @bound[[id, l]] = [@bound[[id, l]] || Float::INFINITY, @free[r]].min
          @free[r] = nil
        end
        # a part that nothing writes holds nothing
        ls.each { |r| @free[r] = @bound[[id, l]] } if @defs[[id, l]].zero?
      end
    end

    def landed(id, l, cyc)
      return if (@defs[[id, l]] -= 1).positive?
      Region.real(@region.regs[id].kind, @num[id])[l].each { |r| @free[r] = cyc }
    end
  end

  class Schedule
    attr_reader :region, :num, :length

    def initialize(region, at, form, num)
      @region, @form, @num = region, form, num
      first = at.values.min || 0
      @at = at.transform_values { |t| t - first }
      @length = (@at.values.max || -1) + 1
    end

    # cycle -> [operation, ..]
    def words
      w = Array.new(@length) { [] }
      @at.each { |id, t| w[t] << XdnaSched.fill(@form[id].text, @num) }
      w
    end

    # cycles after the last word until everything has landed
    def drain
      @at.map { |id, t| t + (@form[id].acc.map { |a| a[2] } + [@form[id].mem&.last || 0]).max }.max.to_i + 1 - @length
    end

    # Replays the words with real registers and compares who wrote what each read sees with the program. copies: the words
    # again after pad empty cycles, as a loop runs them. Returns the first problems.
    # still: memories whose addresses are the same in every copy
    def check(copies: 1, pad: 0, still: [])
      bad = []
      n = @region.nodes
      writes = Hash.new { |h, k| h[k] = [] } # real leaf -> [[cycle, who, bypass]]
      reads = []
      meant = {}
      units = Hash.new { |h, k| h[k] = [] }
      mems = []
      copies.times do |c|
        base = c * (@length + pad)
        n.each do |node|
          f, t = @form[node.id], base + @at[node.id]
          who = [c, node.id]
          f.acc.each do |id, ls, cyc, d, byp|
            next if d
            ls.each do |l|
              key = id ? [c, id, l] : l
              real(id, l).each { |r| reads << [r, t + cyc, byp, id ? meant.fetch(key) : meant[key], who] }
            end
          end
          f.acc.each do |id, ls, cyc, d, byp|
            next unless d
            ls.each do |l|
              meant[id ? [c, id, l] : l] = who
              real(id, l).each { |r| writes[r] << [t + cyc, who, byp] }
            end
          end
          f.res.each { |u, s, len, k| len.times { |i| units[[u, t + s + i]] << [k, who] } }
          mems << [node, t, who] if node.mem
        end
      end
      name = ->(w) { w ? "#{n[w[1]].forms[0].text}#{" (round #{w[0]})" if copies > 1}" : "what was there before" }
      writes.each_value { |ws| ws.sort_by! { |w| w[0] } }
      reads.each do |r, cyc, byp, want, who|
        w = writes[r].reverse.find { |wc, _, wb| wc < cyc || (wc == cyc && wb && wb == byp) }
        bad << "#{name[who]} reads #{name[w && w[1]]}, not #{name[want]}" if (w && w[1]) != want
      end
      used = reads.map(&:first).to_set
      writes.each do |r, ws|
        ws.each_cons(2) { |a, b| bad << "#{name[a[1]]} and #{name[b[1]]} land together" if a[0] == b[0] && used.include?(r) }
      end
      units.each { |(u, t), hs| hs.combination(2) { |a, b| bad << "#{name[a[1]]} and #{name[b[1]]} both hold #{u} in #{t}" unless a[0] == 1 && b[0] == 1 } }
      mems.combination(2) do |(a, ta, wa), (b, tb, wb)|
        next unless @region.store?(a) || @region.store?(b)
        next if wa[0] != wb[0] && !still.include?(a.mem[0])
        next unless a.mem[0] == b.mem[0] && a.mem[1] < b.mem[1] + b.mem[2] && b.mem[1] < a.mem[1] + a.mem[2]
        bad << "#{name[wa]} and #{name[wb]} meet in memory" if ta + @form[a.id].mem[1] >= tb + @form[b.id].mem[0]
      end
      words.each { |w| bad << "no word for #{w.join(' ; ')}" unless XdnaIsa.format(w.map { |o| XdnaIsa.op(o).slot }) || w.empty? }
      bad.uniq
    end

    def real(id, l) = id ? Region.real(@region.regs[id].kind, @num[id])[l] : [l]
  end
end
