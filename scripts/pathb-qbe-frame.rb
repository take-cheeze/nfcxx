#!/usr/bin/env ruby
# Frame registers in temporaries: a pass over the QBE IL that pathb-qbe-emit.rb makes of a mrbbc program.
#   pathb-qbe-frame.rb [--stats] FILE.ssa > OUT.ssa
#
# A lowered method keeps every VM register in its frame, a stack slot that the collector scans. Its address escapes, so QBE
# keeps each store, and loads again after any join with a slow path that calls the runtime. Here each 8-byte word of a frame gets
# a slot of its own whose address does not escape, which QBE turns into temporaries. The frame's memory is brought up to date before every
# call and the words read later are loaded again after it, since only a call can run the collector or a callee. Nothing about types is assumed.
#
# A word written since the last call goes to memory when the function reads it later or the callee may read it (READS). Any other is dead:
# its memory keeps an older value, which the collector may still scan, because a store that may be a word's first and a store of
# nil (the lowering clears dead registers with it) always go to memory as well.
#
# A frame is left alone when a block or a protected region may use it (CAPTURES), and when its address goes anywhere but a load, a store, a call's argument, or the record in another stack
# slot that links the frame for the collector.
module PathbQbeFrame
  # these touch no frame: no store before them, no load after
  PURE_CALLS = %w[$mrbbc_esc_bump $mrbbc_esc_epoch].freeze
  # how many words these read (or write) from each pointer into the frame; any other callee may use all the words from it on
  READS = {
    '$mrbbc_binop_at' => 2, '$mrbbc_getidx_at' => 2, '$mrbbc_getiv_ic' => 1, '$mrbbc_getiv_ic_give' => 1, '$mrbbc_setiv_ic' => 1,
    '$mrbbc_flt_box' => 1, '$mrbbc_flt_lit' => 1, '$mrbbc_no_method' => 1, '$mrbbc_binop' => 1, '$mrbbc_send0' => 1, '$mrbbc_setidx' => 1,
    '$mrbbc_append' => 1, '$mrbbc_ary_push' => 1, '$mrbbc_cslot_set' => 1, '$mrbbc_ary_fbox' => 1
  }.freeze
  # the calls that only a slow path makes
  SLOW = %w[$mrbbc_binop $mrbbc_binop_at $mrbbc_getidx_at $mrbbc_setidx $mrbbc_getiv_ic $mrbbc_getiv_ic_give $mrbbc_setiv_ic $mrbbc_no_method
            $mrbbc_send0 $mrbbc_find_ic_self $mrbbc_method_enter_bind].freeze
  FILLS = /call \$mrbbc_(?:method_enter|gc_enter)\w*\((.*)\)/
  GAIN = 0.6 # a word must save this share of its memory accesses at least: a temporary costs registers
  NIL_WORD = '4' # MRBBC_VALUE=8
  CAPTURES = /call \$mrbbc_\w*(?:block|protect|blk|clo|heap|lambda|proc)/
  RETURNS_TWICE = /call \$_*(?:sig)?setjmp/

  Block = Struct.new(:label, :lines, :succ)
  Stats = Struct.new(:functions, :frames, :words, :left)

  module_function

  def run(text, stats = Stats.new(0, 0, 0, 0))
    out = []
    body = nil
    text.each_line(chomp: true) do |line|
      if body
        body << line
        if line == '}'
          out.concat(function(body, stats))
          body = nil
        end
      elsif line.match?(/\A(?:export )?function /)
        body = [line]
      else
        out << line
      end
    end
    out << ''
    out.join("\n")
  end

  def function(lines, stats)
    stats.functions += 1
    slots = {}
    lines.each { |l| slots[$1] = $2.to_i if l =~ /\A\t(%s\d+) =l alloc\d+ (\d+)\z/ }
    return lines if slots.empty? || lines.any? { |l| l.match?(RETURNS_TWICE) || l.match?(CAPTURES) }
    addr, bad = addresses(lines, slots)
    lines = rematerialize(lines, addr)
    frames = slots.keys.reject { |s| bad[s] }
    linked = frames.select { |s| slots[s] >= 8 && slots[s] % 8 == 0 }
    words = words_of(lines, addr, linked, slots)
    stats.left += slots.size - linked.size
    return lines if words.empty?
    rewrite(lines, addr, words, stats)
  end

  # What each temporary and once-written register holds, when it is the address of a stack slot plus a constant: name => [slot,
  # offset]; and the slots whose address is used in a way the pass does not follow.
  def addresses(lines, slots)
    writes = Hash.new(0)
    lines.each { |l| writes[$1] += 1 if l =~ /\A\tstore\w [^,]+, (%r\d+)\z/ }
    held = {} # register => address
    addr = {}
    slots.each_key { |s| addr[s] = [s, 0] }
    loop do
      before = [addr.size, held.size]
      lines.each do |l|
        case l
        when /\A\t(%t\d+) =l add (%[st]\d+), (-?\d+)\z/ then addr[$1] = [addr[$2][0], addr[$2][1] + $3.to_i] if addr[$2]
        when /\A\t(%t\d+) =l loadl (%r\d+)\z/ then addr[$1] = held[$2] if held[$2]
        when /\A\t(%t\d+) =l copy (%[st]\d+)\z/ then addr[$1] = addr[$2] if addr[$2]
        when /\A\tstorel (%[st]\d+), (%r\d+)\z/ then held[$2] = addr[$1] if addr[$1] && writes[$2] == 1
        end
      end
      break if before == [addr.size, held.size]
    end
    linked = lines.filter_map { |l| l[/\A\tstorel (%[st]\d+), \$mrbbc_rt_gc_top\z/, 1] }.filter_map { |t| addr[t]&.first }
    bad = {}
    lines.each do |l|
      case l
      when /\A\t%s\d+ =l alloc/, /\A\t%t\d+ =l (?:add %[st]\d+, -?\d+|copy %[st]\d+)\z/, /\A\t%t\d+ =\w load\w+ /, /\bcall / then next
      when /\A\tstore\w ([^,]+), (\S+)\z/
        value, to = addr[$1], $2
        next unless value
        next if held[to]                            # a register the pass follows
        next if value[1] == 0 && addr[to] && linked.include?(addr[to][0]) # the collector's record
        bad[value[0]] = true
      else
        l.scan(/%[st]\d+/) { |t| bad[addr[t][0]] = true if addr[t] }
      end
    end
    [addr, bad]
  end

  # A frame address kept in a register is made again where it is used: it is a constant, and QBE folds it into the operand of a load or a
  # store, but one that lives across the function takes a machine register or, worse, a spill slot.
  def rematerialize(lines, addr)
    lines.map do |l|
      next l unless l =~ /\A\t(%t\d+) =l (?:loadl %r\d+|add %t\d+, -?\d+)\z/ && (at = addr[$1])
      "\t#{$1} =l add #{at[0]}, #{at[1]}"
    end
  end

  # The words of the frames that only whole 8-byte loads and stores touch: [slot, offset] => index.
  def words_of(lines, addr, frames, slots)
    use = {}
    no = {}
    lines.each do |l|
      if l =~ /\A\t%t\d+ =(\w) load(\w+) (%[st]\d+)\z/ then kind, at = $1 + $2, addr[$3]
      elsif l =~ /\A\tstore(\w) [^,]+, (%[st]\d+)\z/ then kind, at = $1 * 2, addr[$2]
      else next
      end
      next unless at && frames.include?(at[0])
      whole = kind == 'll' && at[1] % 8 == 0 && at[1] >= 0 && at[1] + 8 <= slots[at[0]]
      if whole then use[at] = true
      else (at[1] - 7..at[1] + 7).each { |o| no[[at[0], o]] = true }
      end
    end
    # a slot that no load reads and no call sees gains nothing, but costs nothing either
    use.keys.reject { |w| no[w] }.each_with_index.to_h
  end

  def rewrite(lines, addr, words, stats)
    blocks, head = blocks_of(lines)
    index = blocks.each_with_index.to_h { |b, i| [b.label, i] }
    succ = blocks.map { |b| b.succ.map { |s| index.fetch(s) } }
    pred = Array.new(blocks.size) { [] }
    succ.each_with_index { |s, i| s.each { |t| pred[t] << i } }

    # each line as [:load, word], [:store, word, whether it must reach memory], [:call, the words the callee may read] or nil
    acts = blocks.map do |b|
      b.lines.map do |l|
        if l =~ /\A\t%t\d+ =l loadl (%[st]\d+)\z/ && (w = words[addr[$1]]) then [:load, w]
        elsif l =~ /\A\tstorel ([^,]+), (%[st]\d+)\z/ && (w = words[addr[$2]]) then [:store, w, $1 == NIL_WORD]
        elsif l =~ /\bcall (\S+?)\((.*)\)/ && !PURE_CALLS.include?($1) then [:call, callee_reads($1, $2, addr, words), $1]
        end
      end
    end
    first_stores(acts, succ, addr, words, blocks)
    held_over_calls(acts, blocks, succ, pred, addr, words)

    freq = frequencies(blocks, acts, succ, pred)
    back = write_back(acts, succ, pred)
    through = write_through(acts, succ, pred)
    kept, passed = choose(acts, freq, back, through, words.size)
    both = kept | passed
    return lines if both == 0
    stats.frames += 1
    each_bit(both) { stats.words += 1 }

    names = Array.new(words.size) { |i| "%f#{i}" }
    places = words.keys
    fresh = 0
    flush = lambda do |w, out|
      slot, off = places[w]
      out << "\t%fv#{fresh} =l loadl #{names[w]}" << "\t%fa#{fresh} =l add #{slot}, #{off}" << "\tstorel %fv#{fresh}, %fa#{fresh}"
      fresh += 1
    end
    reload = lambda do |w, out|
      slot, off = places[w]
      out << "\t%fa#{fresh} =l add #{slot}, #{off}" << "\t%fv#{fresh} =l loadl %fa#{fresh}" << "\tstorel %fv#{fresh}, #{names[w]}"
      fresh += 1
    end

    out = [head]
    blocks.each_with_index do |b, i|
      code = []
      b.lines.each_with_index do |l, j|
        kind, w, must = acts[i][j]
        case kind
        when nil then code << l
        when :call
          each_bit(back.flush[i][j] & kept) { |x| flush.(x, code) }
          code << l
          each_bit(back.live[i][j] & kept | through.live[i][j] & passed) { |x| reload.(x, code) }
        when :load then code << (both >> w & 1 == 1 ? l.sub(/%[st]\d+\z/, names[w]) : l)
        else
          plan = kept >> w & 1 == 1 ? back : through
          code << l if must || both >> w & 1 == 0 || passed >> w & 1 == 1 && through.flush[i][j] != 0
          code << l.sub(/%[st]\d+\z/, names[w]) if both >> w & 1 == 1 && plan.live[i][j] >> w & 1 == 1
        end
      end
      if i == 0 # the slots of the words, and those a path may read before it writes them
        at = code.rindex { |l| l.match?(/=l alloc\d+ /) }
        first = []
        each_bit(both) { |w| first << "\t#{names[w]} =l alloc8 8" }
        each_bit(back.entry & kept | through.entry & passed) { |w| reload.(w, first) }
        code.insert((at || -1) + 1, *first)
      end
      out << b.label
      out.concat(code)
    end
    out << '}'
  end

  # Marks the stores that may be a word's first: the memory holds no value before them.
  def first_stores(acts, succ, addr, words, blocks)
    opened = blocks.map do |b| # what a call that fills the frame leaves written
      b.lines.map { |l| l =~ FILLS ? $1.split(', ').inject(0) { |m, a| (at = addr[a.split(' ').last]) ? m | bits_of(words, at[0]) : m } : 0 }
    end
    step = lambda do |i, m, mark|
      acts[i].each_with_index do |a, j|
        next unless a
        if a[0] == :call then m &= ~opened[i][j]
        elsif a[0] == :store
          a[2] ||= m >> a[1] & 1 == 1 if mark
          m &= ~(1 << a[1])
        end
      end
      m
    end
    raw = forward(succ, (1 << words.size) - 1) { |i, m| step.(i, m, false) }
    raw.each_with_index { |m, i| step.(i, m, true) }
  end

  # A temporary may hold a word's object, or a pointer into it, past the last read of the word: the frame is what keeps the object
  # alive. So a call reads, in effect, each word from which a value that is used after the call was made.
  def held_over_calls(acts, blocks, succ, pred, addr, words)
    from = Hash.new(0) # name => the words its value may be made from
    always = 0
    lines = blocks.flat_map(&:lines)
    # what moves a value: [name, names, words] or, into another stack slot, [nil, names, 0]
    moves = lines.filter_map do |l|
      case l
      when /\A\t(%t\d+) =l loadl (%[str]\d+)\z/ then (w = words[addr[$2]]) ? [$1, [], 1 << w] : [$1, [$2], 0]
      when /\A\t(%t\d+) =l (.*)\z/
        name, rest = $1, $2
        [name, rest.scan(/%[tr]\d+/), rest =~ /\Acall (\S+?)\((.*)\)/ ? callee_reads($1, $2, addr, words) : 0]
      when /\A\tstorel (%t\d+), (\S+)\z/
        if $2.start_with?('%r') then [$2, [$1], 0]
        elsif addr[$2] && !words[addr[$2]] then [nil, [$1], 0]
        end
      end
    end
    loop do
      grown = false
      moves.each do |name, sources, m|
        sources.each { |x| m |= from[x] }
        old = name ? from[name] : always
        next if m | old == old
        grown = true
        name ? from[name] |= m : always |= m
      end
      break unless grown
    end
    names = across_calls(acts, blocks, from).each_with_index.to_h
    uses = blocks.map do |b|
      b.lines.map do |l|
        case l
        when /\A\tstore\w (\S+), (%r\d+)\z/ then [mask_of(names, [$1]), mask_of(names, [$2])]
        when /\A\t(%t\d+) =(.*)\z/
          set, rest = $1, $2
          [mask_of(names, rest.scan(/%[tr]\d+/)), mask_of(names, [set])]
        else [mask_of(names, l.scan(/%[tr]\d+/)), 0]
        end
      end
    end
    # a register whose address a call takes
    lines.each { |l| l.scan(/%r\d+/) { |x| always |= from[x] } if l.include?('call ') }
    _, live = after_lines(uses, succ, pred) { |m, (use, set), _| m & ~set | use }
    made = names.keys.map { |x| from[x] }
    acts.each_with_index do |list, i|
      list.each_with_index do |a, j|
        next unless a && a[0] == :call
        m = always
        each_bit(live[i][j]) { |x| m |= made[x] }
        a[1] |= m
      end
    end
  end

  # The names that hold a word's value, less those written and then only read in one block with no call between.
  def across_calls(acts, blocks, from)
    at = {}
    blocks.each_with_index do |b, i|
      calls = 0
      b.lines.each_with_index do |l, j|
        next if l.include?('=l alloc')
        l.scan(/%[tr]\d+/) do |x|
          next if from[x] == 0
          here = [i, calls]
          at[x] = here if !at.key?(x) && (l.start_with?("\t#{x} =") || l.end_with?(", #{x}") && l.start_with?("\tstore"))
          at[x] = nil if at[x] != here
        end
        calls += 1 if acts[i][j] && acts[i][j][0] == :call
      end
    end
    at.select { |_, v| v.nil? }.keys
  end

  def mask_of(names, list) = list.inject(0) { |m, x| (k = names[x]) ? m | 1 << k : m }

  def bits_of(words, slot) = words.inject(0) { |m, ((s, _), w)| s == slot ? m | 1 << w : m }

  # For each line: the words a call writes to memory before it (for a store: not 0 when it goes to memory at once), and the
  # words whose temporary is read after the line; and those read before the first write of the function.
  Plan = Struct.new(:flush, :live, :entry)

  # A word's stores stay in the temporary; a call that may read the word, or that a later read follows, writes it first.
  def write_back(acts, succ, pred)
    dirty = forward(succ, 0) { |i, m| acts[i].each { |a| m = changed(m, a) if a }; m }
    before = acts.each_with_index.map { |list, i| m = dirty[i]; list.map { |a| was = m; m = changed(m, a) if a; was } }
    wanted = lambda do |m, a, _|
      case a[0]
      when :call then m | a[1]
      when :load then m | 1 << a[1]
      else m & ~(1 << a[1])
      end
    end
    _, needed = after_lines(acts, succ, pred, &wanted)
    flush = acts.each_with_index.map { |list, i| list.each_with_index.map { |a, j| a && a[0] == :call ? before[i][j] & (needed[i][j] | a[1]) : 0 } }
    entry, live = after_lines(acts, succ, pred) { |m, a, at| live_before(m, a, a[0] == :call ? flush[at[0]][at[1]] : 0) }
    Plan.new(flush, live, entry)
  end

  # A word's stores go to memory at once, unless they are dead there; its temporary only saves loads.
  def write_through(acts, succ, pred)
    entry, live = after_lines(acts, succ, pred) { |m, a, _| live_before(m, a, 0) }
    _, needed = after_lines(acts, succ, pred) do |m, a, (i, j)|
      case a[0]
      when :call then m | a[1] | live[i][j]
      when :load then m
      else m & ~(1 << a[1])
      end
    end
    Plan.new(acts.each_with_index.map { |list, i| list.each_with_index.map { |a, j| a && a[0] == :store ? needed[i][j] & 1 << a[1] : 0 } }, live, entry)
  end

  # The set after each line, going backward: [the set at the function's start, block => line => set]
  def after_lines(acts, succ, pred)
    from, to = backward(succ, pred) do |i, m|
      list = acts[i]
      (list.size - 1).downto(0) { |j| m = yield(m, list[j], [i, j]) if list[j] }
      m
    end
    after = acts.each_with_index.map do |list, i|
      m = to[i]
      sets = Array.new(list.size, 0)
      (list.size - 1).downto(0) do |j|
        sets[j] = m
        m = yield(m, list[j], [i, j]) if list[j]
      end
      sets
    end
    [from[0], after]
  end

  # Which words to keep by write_back and which by write_through: the cheaper by the estimated number of memory accesses; a word
  # that neither makes cheaper stays in memory.
  def choose(acts, freq, back, through, n)
    plain = Array.new(n, 0.0)
    b = Array.new(n, 0.0)
    t = Array.new(n, 0.0)
    each_bit(back.entry) { |w| b[w] += 1 }
    each_bit(through.entry) { |w| t[w] += 1 }
    acts.each_with_index do |list, i|
      f = freq[i]
      list.each_with_index do |a, j|
        next unless a
        case a[0]
        when :call
          each_bit(back.flush[i][j]) { |w| b[w] += f }
          each_bit(back.live[i][j]) { |w| b[w] += f }
          each_bit(through.live[i][j]) { |w| t[w] += f }
        when :load then plain[a[1]] += f
        else
          plain[a[1]] += f
          b[a[1]] += f if a[2]
          t[a[1]] += f if a[2] || through.flush[i][j] != 0
        end
      end
    end
    kept = passed = 0
    n.times do |w|
      best = [b[w], t[w]].min
      next unless best < plain[w] * GAIN
      if t[w] <= b[w] then passed |= 1 << w else kept |= 1 << w end
    end
    [kept, passed]
  end

  # How often each block runs, against once for the function: 8 times more per loop, and 16 times less on a branch to a slow path.
  def frequencies(blocks, acts, succ, pred)
    n = blocks.size
    order = []
    state = Array.new(n, 0)
    inner = Hash.new # edges to a loop's head
    stack = [[0, 0]]
    state[0] = 1
    until stack.empty?
      i, k = stack.last
      if k < succ[i].size
        stack.last[1] += 1
        t = succ[i][k]
        if state[t] == 0
          state[t] = 1
          stack << [t, 0]
        elsif state[t] == 1 then inner[[i, t]] = true
        end
      else
        state[i] = 2
        order << i
        stack.pop
      end
    end
    cold = Array.new(n) { |i| acts[i].any? { |a| a && a[0] == :call && SLOW.include?(a[2]) } || blocks[i].lines.last.to_s.start_with?("\thlt") }
    order.each { |i| cold[i] ||= !succ[i].empty? && succ[i].all? { |t| cold[t] && !inner[[i, t]] } }
    depth = Array.new(n, 0)
    inner.keys.group_by(&:last).each do |h, edges|
      body = { h => true }
      work = edges.map(&:first)
      until work.empty?
        i = work.pop
        next if body[i]
        body[i] = true
        work.concat(pred[i])
      end
      body.each_key { |i| depth[i] += 1 }
    end
    share = Array.new(n, 0.0)
    share[0] = 1.0
    order.reverse_each do |i|
      to = succ[i].reject { |t| inner[[i, t]] }
      next if to.empty?
      weights = to.map { |t| cold[t] ? 1.0 : 16.0 }
      sum = weights.sum
      to.each_with_index { |t, k| share[t] += share[i] * weights[k] / sum }
    end
    Array.new(n) { |i| share[i] * 8.0**[depth[i], 6].min }
  end

  def callee_reads(name, args, addr, words)
    m = 0
    n = READS[name]
    args.split(', ').each do |a|
      slot, off = addr[a.split(' ').last]
      next unless slot
      words.each { |(s, o), w| m |= 1 << w if s == slot && o >= off && (n.nil? || o < off + 8 * n) }
    end
    m
  end

  def changed(dirty, act)
    case act[0]
    when :call then 0
    when :store then act[2] ? dirty & ~(1 << act[1]) : dirty | 1 << act[1]
    else dirty
    end
  end

  def live_before(live, act, written)
    case act[0]
    when :call then written
    when :load then live | 1 << act[1]
    else live & ~(1 << act[1])
    end
  end

  def blocks_of(lines)
    blocks = []
    lines[1...-1].each do |l|
      if l.start_with?('@') then blocks << Block.new(l, [], [])
      else blocks.last.lines << l
      end
    end
    blocks.each_with_index do |b, i|
      last = b.lines.last.to_s
      b.succ = case last
               when /\A\tjmp (@\S+)/ then [$1]
               when /\A\tjnz [^,]+, (@[^,\s]+), (@\S+)/ then [$1, $2].uniq
               when /\A\t(?:ret|hlt)\b/ then []
               else [blocks[i + 1].label]
               end
    end
    [blocks, lines[0]]
  end

  # The set at the start of each block: the union over its predecessors of what the block (block number, set at its start) makes
  def forward(succ, start)
    at = Array.new(succ.size, 0)
    at[0] = start
    work = (0...succ.size).to_a
    queued = Array.new(succ.size, true)
    until work.empty?
      i = work.shift
      queued[i] = false
      o = yield i, at[i]
      succ[i].each do |s|
        next if at[s] | o == at[s]
        at[s] |= o
        next if queued[s]
        queued[s] = true
        work << s
      end
    end
    at
  end

  # the sets at the start and at the end of each block, the end's the union over its successors
  def backward(succ, pred)
    from = Array.new(succ.size, 0)
    to = Array.new(succ.size, 0)
    work = (0...succ.size).to_a.reverse
    queued = Array.new(succ.size, true)
    until work.empty?
      i = work.shift
      queued[i] = false
      to[i] = succ[i].inject(0) { |o, s| o | from[s] }
      f = yield i, to[i]
      next if f == from[i]
      from[i] = f
      pred[i].each do |q|
        next if queued[q]
        queued[q] = true
        work << q
      end
    end
    [from, to]
  end

  def each_bit(m)
    i = 0
    while m != 0
      yield i if m & 1 != 0
      m >>= 1
      i += 1
    end
  end
end

if $PROGRAM_NAME == __FILE__
  stats = ARGV.delete('--stats') ? PathbQbeFrame::Stats.new(0, 0, 0, 0) : nil
  abort 'usage: pathb-qbe-frame.rb [--stats] FILE.ssa' unless ARGV.size == 1
  $stdout.write(PathbQbeFrame.run(File.read(ARGV[0]), stats || PathbQbeFrame::Stats.new(0, 0, 0, 0)))
  warn "functions #{stats.functions}, with a frame in temporaries #{stats.frames}, words #{stats.words}, slots left alone #{stats.left}" if stats
end
