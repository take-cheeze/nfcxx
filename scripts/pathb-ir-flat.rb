#!/usr/bin/env ruby
# frozen_string_literal: true

# The Path B IR as flat arrays, and the passes of scripts/pathb-ir-opt.rb that scripts/pathb-cc.rb runs, written on them, with the
# same output byte for byte (tests/pathb-ir-flat/run.sh compares them). docs/notes/pathb-ir-flat.md has the measurements.
#
#   scripts/pathb-ir-flat.rb [--prune-unused] [--strip-leaf-eh] [--inline] [--hoist-pure] [--shrink-eh-frames] [--scope-facts]
#                            [--max-depth=N] [--max-callee=N] [--max-caller=N] [--big-caller=N] [--max-growth=F] [--max-plain-growth=F] [--max-tiny=N] [--tiers=A,B]
#                            [--nothrow-extern=NAME,NAME] [--drop-imported=FILE] [--unit-budgets=FILE] [--report]
#                            [--parts=N [--min=BYTES] [--min-total=BYTES] [--jobs=N] --prefix=PATH] [FILE.ir | -]
#
# --parts: the module as parts that are compiled side by side (FlatSplit), or on standard output when it is not cut.
#
# Exit status 3: the module or an option needs a part of pathb-ir-opt.rb that is not here (dynamic exception specifications, device
# modules, policies); nothing is written.
#
# pathb-ir-opt.rb holds the IR as nested Arrays of Strings: an object for every form and for every atom. Here a top-level form is
# two parallel Arrays (FlatForm), one entry per node, in the order of the text:
#   op[i]    a form: its head, a Symbol (:load), or nil when it has none (an empty form, or one that starts with a form, a name or
#            a number); an atom: a word is a Symbol too (int, volatile), a register %N is the Integer -(N + 1), anything else (a
#            quoted name, a number) is the index of its text in FlatIR#names
#   span[i]  a form: the number of its nodes, itself included, so i + span[i] is what follows it; an atom: 0
# The head of a form is not a node of its own: the children of the form at i start at i + 1. The spans are relative, so a run of
# whole forms is copied as it is, wherever it goes.
#
# It keeps to the Ruby that mrbbc compiles (the driver's helpers): no Regexp, no Marshal.

# YJIT, where the Ruby has it, as in pathb-ir-opt.rb (PATHB_IR_OPT_JIT=0: the interpreter)
if RUBY_ENGINE == "ruby" && defined?(RubyVM::YJIT) && RubyVM::YJIT.respond_to?(:enable) && ENV["PATHB_IR_OPT_JIT"] != "0"
  RubyVM::YJIT.enable
end

class FlatError < StandardError; end
class FlatUnsupported < StandardError; end

class FlatForm
  attr_reader :op, :span
  # What the inliner keeps of a function: sym its name's number, count and cost its size (node_count, node_cost), refs the
  # numbers of the functions it names (one entry per reference), sites its calls of the module's functions (three entries each:
  # the statement's index, the call's, the callee's number), top its largest register number
  # walked: what a lane found in its body for body_facts ([frame or named, returns, asm]), when a lane walked it
  attr_accessor :sym, :count, :cost, :refs, :sites, :top, :head_facts, :body_facts, :info, :walked

  def initialize(op, span)
    @op = op
    @span = span
  end

  # The indexes of the children of the form at i, from its k-th on.
  def children(i, k = 0)
    out = []
    span = @span
    j = i + 1
    stop = i + span[i]
    while j < stop
      out << j if k <= 0
      k -= 1
      j += span[j] == 0 ? 1 : span[j]
    end
    out
  end

  # The index of the k-th child of the form at i (0: the first), or -1.
  def child(i, k)
    span = @span
    j = i + 1
    stop = i + span[i]
    while j < stop
      return j if k == 0
      k -= 1
      j += span[j] == 0 ? 1 : span[j]
    end
    -1
  end

  # Whether a form with the head h is at i.
  def form?(i, h)
    i >= 0 && @op[i] == h && @span[i] > 0
  end
end

# Work on a range of items by lanes: threads of the compiled helper that read this process's objects and whose results it
# takes over without a copy (ThreadRactor, docs/notes/mrbbc-thread-ractor.md). A lane must only read what it did not make.
module FlatLanes
  MOST = 8      # lanes: past this the starts and the joins cost what the lanes save
  LEAST = 256   # items for a lane to be worth its start

  # --lanes-min (the tests): lanes for as few items as n each
  def self.least=(n)
    @least = n
  end

  # The results of the block for [from, to) of each of up to `jobs` ranges that cover [0, n), in order; nil when there are no such
  # threads here (CRuby, a helper built without them) or too few items, and the caller does the work itself. An error of a lane
  # is raised here, after every lane has ended.
  def self.run(n, jobs, &work)
    lanes = [jobs, MOST, n / (@least || LEAST)].min
    return nil if lanes < 2

    cuts = []
    (lanes + 1).times { |k| cuts << n * k / lanes }
    ranges(cuts, &work)
  end

  # The same for items of unlike sizes: weights has each one's (the nodes of a function), and the ranges are of about the
  # same weight, so that no lane is left with the large ones.
  def self.run_by(weights, jobs, &work)
    n = weights.length
    lanes = [jobs, MOST, n / (@least || LEAST)].min
    return nil if lanes < 2

    total = 0
    weights.each { |w| total += w }
    cuts = [0]
    sum = 0
    weights.each_with_index do |w, i|
      sum += w
      cuts << i + 1 if cuts.length < lanes && sum * lanes >= total * cuts.length
    end
    cuts << n if cuts[-1] != n
    ranges(cuts, &work)
  end

  # The results of the block for [cuts[k], cuts[k + 1]) of each k, by a lane each.
  def self.ranges(cuts, &work)
    workers = []
    begin
      # (a block of its own for each lane: its bounds are that block's variables, which no later lane's start changes)
      (cuts.length - 1).times do |k|
        from = cuts[k]
        to = cuts[k + 1]
        workers << ThreadRactor.new { work.call(from, to) }
      end
    rescue NameError, NotImplementedError
      return nil if workers.empty?
    end
    results = []
    failed = nil
    workers.each do |w|
      begin
        results << ThreadRactor.value_of(w)
      rescue StandardError => e
        failed ||= e
      end
    end
    raise failed if failed

    results
  end
end

class FlatIR
  # the kinds of the atoms in names
  OTHER = 0
  FUNC = 1      # &"f"
  LOCAL = 2     # $"x"
  EH_TOP = 3    # @"__curr_eh_stack_entry"
  GLOBAL = 4    # any other @"x"
  STRING = 5    # "x"

  attr_reader :forms, :names, :kinds, :syms, :texts
  attr_reader :nothrow    # the number of a name -> FlatPass#nothrow?, once asked (or --nothrow-extern)

  def initialize
    @forms = []
    @names = []    # the text of an atom that is no word and no register
    @kinds = []    # its kind
    @syms = []     # the number of the name it quotes ("f", $"f", &"f" and @"f" have one), or -1
    @texts = []    # the number of a name -> its text
    @nothrow = []
    @number = {}
    @short = {}    # an atom of up to 7 bytes, as the Integer of its bytes -> its op
    @long = {}     # a longer atom's text -> its op
  end

  # Whether the atom's first byte makes it a word: a letter or an underscore.
  def word_byte?(b)
    (b >= 97 && b <= 122) || (b >= 65 && b <= 90) || b == 95
  end

  def number_of(text)
    k = @number[text]
    if k.nil?
      k = @texts.length
      @number[text] = k
      @texts << text
    end
    k
  end

  # The op of a register's text, or nil when s is none.
  def register(s)
    n = s.bytesize
    return nil if n < 2

    k = 0
    j = 1
    while j < n
      d = s.getbyte(j)
      return nil if d < 48 || d > 57

      k = k * 10 + d - 48
      j += 1
    end
    raise FlatUnsupported, "a register with a leading zero" if n > 2 && s.getbyte(1) == 48

    -(k + 1)
  end

  def make_atom(s)
    b = s.getbyte(0)
    return s.to_sym if word_byte?(b)

    if b == 37
      r = register(s)
      return r if r
      raise FlatUnsupported, "an atom that starts with % and is no register" if s.bytesize > 1
    end
    kind = OTHER
    sym = -1
    if b == 34
      kind = STRING
      sym = number_of(s.byteslice(1, s.bytesize - 2))
    elsif (b == 36 || b == 38 || b == 64) && s.getbyte(1) == 34
      kind = b == 36 ? LOCAL : (b == 38 ? FUNC : (s == "@\"__curr_eh_stack_entry\"" ? EH_TOP : GLOBAL))
      sym = number_of(s.byteslice(2, s.bytesize - 3))
    end
    add_name(s, kind, sym)
  end

  # A new atom that is not looked up again by its text (a copy's own names).
  def add_name(s, kind, sym)
    @names << s
    @kinds << kind
    @syms << sym
    @names.length - 1
  end

  # The name in the atom a ("x", $"x"), without its quotes.
  def unquoted(a)
    s = @names[a]
    @kinds[a] == STRING ? s.byteslice(1, s.bytesize - 2) : s.byteslice(2, s.bytesize - 3)
  end

  # The atom $"x" of the atom "x". A copy's name (no syms) has it right after itself (FlatInline#copy_name).
  def local_of(a)
    @syms[a] < 0 ? a + 1 : atom("$" + @names[a])
  end

  # The op of an atom's text.
  def atom(s)
    n = s.bytesize
    if n <= 7
      key = 0
      i = 0
      while i < n
        key = key * 256 + s.getbyte(i)
        i += 1
      end
      @short[key] ||= make_atom(s)
    else
      @long[s] ||= make_atom(s)
    end
  end

  # A text of this size or more is read by several lanes (read_lanes); --lanes-min=BYTES sets it (the tests: small files too;
  # under FlatLanes::LEAST it is also the items a lane of FlatLanes takes at least)
  LANES_MIN = 1 << 20
  attr_accessor :lanes_min

  # Reads a module's text in up to `lanes` pieces at once, each by a thread of its own (ThreadRactor, a compiled helper with
  # worker threads: docs/notes/mrbbc-thread-ractor.md), and gives the atoms the numbers one reader gives them. A lane has its
  # own table of names, so no lane waits for another; the tables are joined afterwards, lane by lane in the text's order, which
  # is the order one reader meets the names in. Where there are no such threads (CRuby, a helper without them), or the text is
  # not cut at the starts of lines that begin a form, one reader reads it.
  def read_lanes(text, lanes)
    n = text.bytesize
    lanes = FlatLanes::MOST if lanes > FlatLanes::MOST
    return read(text) if lanes < 2 || n < (@lanes_min || LANES_MIN)

    cuts = [0]
    k = 1
    while k < lanes
      i = n / lanes * k
      i += 1 while i < n && !(text.getbyte(i) == 10 && text.getbyte(i + 1) == 40)
      cuts << i + 1 if i + 1 < n && i + 1 > cuts[-1]
      k += 1
    end
    cuts << n
    return read(text) if cuts.length < 3

    workers = []
    begin
      # (sliced once here: the runtime then gives a lane its piece without a copy, mrbbc-thread-ractor.md)
      text.byteslice(0, n)
      shared = ThreadRactor.make_shareable(text)
      # (a block of its own for each lane: its bounds are that block's variables, which no later lane's start changes)
      (cuts.length - 1).times do |lane_at|
        from = cuts[lane_at]
        to = cuts[lane_at + 1]
        workers << ThreadRactor.new do
          lane = FlatIR.new
          lane.read(shared.byteslice(from, to - from))
          lane
        end
      end
    rescue NameError, NotImplementedError
      return read(text) if workers.empty?
    end
    parts = []
    failed = nil
    workers.each do |w|
      begin
        parts << ThreadRactor.value_of(w)
      rescue FlatError, FlatUnsupported => e
        failed ||= e
      end
    end
    # (a lane that could not read its piece: the cut was no boundary, or the text is one that no reader takes; one reader says)
    return read(text) if failed || parts.length != workers.length

    parts.each { |lane| join_lane(lane) }
    self
  end

  # The forms of a lane become this module's: each of its atoms gets this module's number for its text.
  def join_lane(lane)
    numbers = lane.names.map { |s| atom(s) }
    lane.forms.each do |f|
      op = f.op
      i = 0
      m = op.length
      while i < m
        a = op[i]
        op[i] = numbers[a] if a.is_a?(Integer) && a >= 0
        i += 1
      end
      @forms << f
    end
  end

  # Reads a module's text. The atoms are looked up by their bytes: a short one (most are) makes no String.
  def read(text)
    op = []
    span = []
    short = @short
    long = @long
    open = []       # the forms that are not closed
    head = false    # the next atom, if it is a word, is the head of the form just opened
    i = 0
    n = text.bytesize
    while i < n
      b = text.getbyte(i)
      if b == 32 || b == 10 || b == 9 || b == 13
        i += 1
      elsif b == 40    # (
        open << op.length
        op << nil
        span << 0
        head = true
        i += 1
      elsif b == 41    # )
        raise FlatError, "unbalanced ')' in IR" if open.empty?

        k = open.pop
        span[k] = op.length - k
        head = false
        i += 1
        if k == 0
          @forms << FlatForm.new(op.dup, span.dup)    # (copies of their exact size: op and span grow by doubling)
          op.clear
          span.clear
        end
      else
        j = i
        if b == 34 || ((b == 36 || b == 38 || b == 64) && text.getbyte(i + 1) == 34)   # "..." $"..." &"..." @"..."
          j += b == 34 ? 1 : 2
          while true
            raise FlatError, "unterminated string in IR" if j >= n

            d = text.getbyte(j)
            break if d == 34

            j += d == 92 ? 2 : 1
          end
          j += 1
          key = 0
          if j - i <= 7
            k = i
            while k < j
              key = key * 256 + text.getbyte(k)
              k += 1
            end
          end
        else
          key = 0
          while j < n
            d = text.getbyte(j)
            break if d == 32 || d == 41 || d == 40 || d == 10 || d == 9 || d == 13

            key = key * 256 + d if j - i < 7
            j += 1
          end
          key = 0 if j - i > 7
        end
        if key != 0
          atom = short[key]
          if atom.nil?
            atom = make_atom(text.byteslice(i, j - i))
            short[key] = atom
          end
        else
          s = text.byteslice(i, j - i)
          atom = long[s]
          if atom.nil?
            atom = make_atom(s)
            long[s] = atom
          end
        end
        if open.empty?
          @forms << FlatForm.new([atom], [0])   # (a comment of a hand-written file: kept as it is)
        elsif head && atom.is_a?(Symbol)
          op[op.length - 1] = atom
        else
          op << atom
          span << 0
        end
        head = false
        i = j
      end
    end
    raise FlatError, "unbalanced '(' in IR" unless open.empty?

    self
  end

  # The text of an atom.
  def atom_text(a)
    if a.is_a?(Symbol)
      a.name
    elsif a < 0
      "%" + (-a - 1).to_s
    else
      @names[a]
    end
  end

  # The form f, appended to buf as pathb-ir-opt.rb's show_to writes it: one space between the children.
  def show(buf, f) = show_kept(buf, f, nil, nil)

  # show with the text of each head and of each register kept in words and regs (the caller's own, one for many forms): a
  # head's name and a number's digits are new Strings each time they are asked for, which a lane never collects.
  def show_kept(buf, f, words, regs)
    op = f.op
    span = f.span
    names = @names
    return buf << atom_text(op[0]) if span[0] == 0

    ends = []
    n = op.length
    close = n    # the end of the innermost open form
    first = true
    i = 0
    while i < n
      buf << " " unless first
      a = op[i]
      if span[i] != 0
        buf << "("
        ends << close
        close = i + span[i]
        if a.nil?
          first = true
        else
          buf << (words ? (words[a] ||= a.name) : a.name)
          first = false
        end
      else
        if a.is_a?(Symbol)
          buf << (words ? (words[a] ||= a.name) : a.name)
        elsif a < 0
          if regs then buf << (regs[-a - 1] ||= "%" + (-a - 1).to_s)
          else buf << "%" << (-a - 1).to_s
          end
        else
          buf << names[a]
        end
        first = false
      end
      i += 1
      while i == close && i < n
        buf << ")"
        close = ends.pop
        first = false
      end
    end
    while ends.length > 0
      buf << ")"
      ends.pop
    end
    buf
  end
end

# external_root? of pathb-ir-opt.rb, of a function or global
def flat_external_root?(f)
  op = f.op
  span = f.span
  return false if op[0] == :data

  local = false
  j = 2
  stop = op.length
  while j < stop
    n = span[j]
    if n != 0
      h = op[j]
      return true if h == :constructor || h == :destructor || h == :thread || h == :used

      if h == :weak
        return true if n > 1 && (span[j + 1] == 0 ? 1 : span[j + 1]) == n - 1   # (weak attr)

        local = true
      elsif h == :static
        local = true
      end
      j += n
    else
      j += 1
    end
  end
  !local
end

# Before the module is read: the text of the definitions that --prune-unused would drop is left out, so that it is not made
# atoms and forms first (a unit of <regex> or of a compile-time library is a few used functions among thousands of inline ones:
# reading them was most of this script's time). It works on the text as the front end lays it out (be/nfcxx_ir.c: a form of the
# module starts a line, what is in it is on that line or on indented ones) and keeps at least what FlatPrune keeps, which
# runs after it as before: a name counts as used wherever a kept form has it in quotes, a definition is a root unless its
# own children say `(static)` or `(weak)` and nothing in it says constructor, destructor, thread, used or a weak
# attribute, and what an x87 thunk names stays. Any other layout (a hand-written file, the one-line forms of
# pathb-ir-opt.rb where a definition's linkage is not found) is read whole. NFCXX_IR_FLAT_PREFILTER=0 turns it off.
# What a reader of a piece of the text found: where its chunks start, the name each defines (nil: it stays), whether that
# definition is a root, and the names that the chunks that stay have in quotes.
class FlatChunks
  attr_accessor :starts, :names, :roots, :seeds
end

class FlatPrefilter
  # jobs: the lanes the chunks are found and told apart by, a piece of the text each (threads of the compiled helper, as
  # FlatIR#read_lanes), for a text of lanes_min bytes or more. The search from the roots is one thread's: its rounds are too
  # short for a lane to pay (a lane starts with cold caches). The answer is the one reader's.
  attr_accessor :jobs, :lanes_min

  def initialize
    @jobs = 1
    @lanes_min = FlatIR::LANES_MIN
  end

  # The chunks of text[from, to), or nil when the text is not laid out as this knows. A piece starts where a line starts.
  def scan(text, from, to)
    starts = []
    i = from
    while i < to
      b = text.getbyte(i)
      if b == 40
        starts << i
      elsif b != 32 && b != 10 && b != 9 && b != 13
        return nil   # something else starts a line: not the layout this knows
      end
      nl = text.index("\n", i)
      break if nil == nl

      i = nl + 1
    end
    count = starts.length
    starts << to
    names = []      # of the chunk k: the name it defines, or nil (it stays)
    roots = []
    seeds = []
    k = 0
    while k < count
      c = text.byteslice(starts[k], starts[k + 1] - starts[k])
      if c.count("(") != c.count(")") || c.count("\"") % 2 != 0 || c.include?("\\")
        inside = strings(c)
        return nil if nil == inside

        depth = c.count("(") - c.count(")")
        inside.each { |x| depth -= x.count("(") - x.count(")") }
        return nil if depth != 0
      end
      kind = c.start_with?("(function \"") ? 1 : (c.start_with?("(global \"") ? 2 : (c.start_with?("(data \"") ? 3 : 0))
      nm = kind == 0 ? nil : defined_name(c, kind == 1 ? 11 : (kind == 2 ? 9 : 7))
      if nil == nm
        inside = strings(c)
        return nil if nil == inside

        inside.each { |x| seeds << x }
        inside.each { |x| seeds << "__nfcxx_ldr_" + x } if c.start_with?("(x87-thunk ")
        names << nil
        roots << false
      else
        names << nm
        roots << (kind != 3 && !local?(c))
      end
      k += 1
    end
    starts.pop
    found = FlatChunks.new
    found.starts = starts
    found.names = names
    found.roots = roots
    found.seeds = seeds
    found
  end

  # scan of the whole text by lanes, a piece each, in the text's order; nil when one reader is to do it (no such threads, a small
  # text, no line to cut at).
  def scan_lanes(text)
    n = text.bytesize
    lanes = @jobs > FlatLanes::MOST ? FlatLanes::MOST : @jobs
    return nil if lanes < 2 || n < @lanes_min

    cuts = [0]
    k = 1
    while k < lanes
      i = n / lanes * k
      i += 1 while i < n && !(text.getbyte(i) == 10 && text.getbyte(i + 1) == 40)
      cuts << i + 1 if i + 1 < n && i + 1 > cuts[-1]
      k += 1
    end
    cuts << n
    return nil if cuts.length < 3

    workers = []
    begin
      # (sliced once here: the runtime then gives a lane each chunk without a copy, mrbbc-thread-ractor.md)
      text.byteslice(0, n)
      shared = ThreadRactor.make_shareable(text)
      # (a block of its own for each lane: its bounds are that block's variables, which no later lane's start changes)
      (cuts.length - 1).times do |at|
        from = cuts[at]
        to = cuts[at + 1]
        workers << ThreadRactor.new { scan(shared, from, to) }
      end
    rescue NameError, NotImplementedError
      return nil if workers.empty?
    end
    pieces = workers.map { |w| ThreadRactor.value_of(w) }
    pieces.length == cuts.length - 1 ? pieces : nil
  end

  # The names in quotes in the chunks that seen does not have, each once; nil when a quote is not closed.
  def names_of(text, starts, chunks, seen)
    out = []
    mine = {}
    k = 0
    to = chunks.length
    while k < to
      d = chunks[k]
      inside = strings(text.byteslice(starts[d], starts[d + 1] - starts[d]))
      return nil if nil == inside

      inside.each do |x|
        next if seen[x] || mine[x]

        mine[x] = true
        out << x
      end
      k += 1
    end
    out
  end

  # The text with the unused definitions left out, or nil when all of it is to be read.
  def run(whole)
    text = whole.b   # (bytes: a name may be in any encoding, and the places are bytes)
    n = text.bytesize
    pieces = scan_lanes(text) || [scan(text, 0, n)]
    starts = []
    name = []
    root = []
    queue = []
    pieces.each do |found|
      return nil if nil == found

      starts.concat(found.starts)
      name.concat(found.names)
      root.concat(found.roots)
      queue.concat(found.seeds)
    end
    return nil if starts.length < 2
    return nil unless text.byteslice(0, starts[0]).strip.empty?

    count = starts.length
    starts << n
    defs = {}       # a name -> the chunks that define it
    k = 0
    while k < count
      nm = name[k]
      unless nil == nm
        (defs[nm] ||= []) << k
        queue << nm if root[k]
      end
      k += 1
    end
    # (vtable_root? of FlatPrune, with the functions that are roots here)
    prefixes = []
    k = 0
    while k < count
      prefixes << name[k] if root[k] && text.getbyte(starts[k] + 1) == 102   # (function
      k += 1
    end
    defs.each_key do |nm|
      next unless nm.start_with?("_ZTV") && !nm.start_with?("_ZTVZ")

      inner = nm.byteslice(4, nm.bytesize - 4)
      inner = inner.byteslice(1, inner.bytesize - 2) if inner.start_with?("N") && inner.end_with?("E")
      a = "_ZN" + inner
      b = "_ZNK" + inner
      queue << nm if prefixes.any? { |fn| fn.start_with?(a) || fn.start_with?(b) }
    end
    # what the roots reach, a round at a time: the chunks that the names of the round before define, then the names in those
    # (each name once a round)
    seen = {}
    keep = []
    until queue.empty?
      fresh = []
      queue.each do |nm|
        next if seen[nm]

        seen[nm] = true
        of = defs[nm]
        next if nil == of

        of.each do |d|
          next if keep[d]

          keep[d] = true
          fresh << d
        end
      end
      queue = names_of(text, starts, fresh, seen)
      return nil if nil == queue
    end
    out = whole.byteslice(0, 0)
    dropped = 0
    k = 0
    while k < count
      if nil == name[k] || keep[k]
        out << whole.byteslice(starts[k], starts[k + 1] - starts[k])
      else
        dropped += 1
      end
      k += 1
    end
    dropped == 0 ? nil : out
  end

  # What is in quotes in c, each without its quotes (the names: "x", $"x", &"x", @"x"), or nil when a quote is not closed.
  def strings(c)
    out = []
    p = c.index("\"")
    until nil == p
      q = p + 1
      while true
        q = c.index("\"", q)
        return nil if nil == q

        back = q - 1
        back -= 1 while back > p && c.getbyte(back) == 92
        break if (q - 1 - back) % 2 == 0

        q += 1
      end
      out << c.byteslice(p + 1, q - p - 1)
      p = c.index("\"", q + 1)
    end
    out
  end

  # The name that the definition c gives, which starts at at; nil unless it is a plain one that a space or the line's end follows
  # and the chunk is the one form (it ends where its last parenthesis closes).
  def defined_name(c, at)
    q = c.index("\"", at)
    return nil if nil == q || q == at

    nm = c.byteslice(at, q - at)
    return nil if nm.include?("\\")

    after = c.getbyte(q + 1)
    return nil unless after == 32 || after == 10
    return nil unless c.rstrip.end_with?(")")

    nm
  end

  # Whether flat_external_root? says no to the definition c: one of its own children is (static ...) or (weak), and nothing in it
  # is one of the heads that make a root whatever else it says.
  def local?(c)
    return false if c.include?("(constructor") || c.include?("(destructor") || c.include?("(thread") || c.include?("(used") ||
                    c.include?("(weak ")

    ["(static)", "(static ", "(weak)"].each do |mark|
      at = c.index(mark)
      tries = 0
      until nil == at || tries == 4
        return true if depth_at(c, at) == 1

        tries += 1
        at = c.index(mark, at + 1)
      end
    end
    false
  end

  # How many forms are open in c before the byte at stop, or -1 when that is inside quotes.
  def depth_at(c, stop)
    head = c.byteslice(0, stop)
    inside = strings(head)
    return -1 if nil == inside

    depth = head.count("(") - head.count(")")
    inside.each { |x| depth -= x.count("(") - x.count(")") }
    depth
  end
end

# --prune-unused (prune_pass of pathb-ir-opt.rb with UNUSED_ROOTS): the functions, globals and data that a definition of external
# linkage reaches by name.
class FlatPrune
  def initialize(ir)
    @ir = ir
  end

  # The number of the name in the atom at i of f, or -1.
  def name_at(f, i)
    a = f.op[i]
    a.is_a?(Integer) && a >= 0 && f.span[i] == 0 ? @ir.syms[a] : -1
  end

  # The names that an x87 thunk's symbol reaches (see prune_pass): [the symbol, the name it keeps], or nil
  def thunk(f)
    k = f.op[1]
    s = @ir.texts[name_at(f, 2)]
    if k == :entry || k == :entryc
      [s, "__nfcxx_ldr_" + s]
    elsif k == :call || k == :callc
      ["__nfcxx_x87c_" + s, s]
    elsif k == :callv || k == :callvc
      a = @ir.atom_text(f.op[3])
      tail = name_at(f, 3) >= 0 ? "_A" + a.byteslice(1, a.bytesize - 2) + "R" + @ir.atom_text(f.op[4])
                                : "_I" + a + "S" + @ir.atom_text(f.op[4]) + "V" + @ir.atom_text(f.op[5])
      ["__nfcxx_x87cv_" + s + tail, s]
    end
  end

  # The forms that stay, of forms.
  def run(forms, report)
    ir = @ir
    syms = ir.syms
    defs = []      # the number of a name -> the form that defines it (the last one), or nil
    order = []     # the numbers of the names that have one
    keeps = {}     # the number of a thunk's symbol -> the number of the name it keeps
    queue = []
    forms.each do |f|
      next if f.span[0] == 0

      h = f.op[0]
      if h == :function || h == :global || h == :data
        s = name_at(f, 1)
        order << s if defs[s].nil?
        defs[s] = f
      elsif h == :"x87-thunk"
        t = thunk(f)
        keeps[ir.number_of(t[0])] = ir.number_of(t[1]) if t
      elsif h == :alias && f.op.length > 2
        queue << name_at(f, 2)    # an alias is kept, so its target is
      end
    end
    prefixes = {}  # the names of the external functions, for the vtables
    order.each do |s|
      next unless flat_external_root?(defs[s])

      queue << s
      prefixes[ir.texts[s]] = true if defs[s].op[0] == :function
    end
    order.each { |s| queue << s if vtable_root?(ir.texts[s], prefixes) }
    seen = []
    kept = 0
    until queue.empty?
      s = queue.pop
      next if s < 0 || seen[s]

      seen[s] = true
      kept += 1
      t = keeps[s]
      queue << t if t
      f = defs[s]
      next if f.nil?

      op = f.op
      stop = op.length
      j = 2
      while j < stop
        a = op[j]
        if a.is_a?(Integer) && a >= 0
          c = syms[a]
          queue << c if c >= 0 && !seen[c] && (defs[c] || keeps[c])
        end
        j += 1
      end
    end
    $stderr.write("pathb-ir-flat: kept #{kept} of #{order.length} functions and objects\n") if report
    forms.select do |f|
      h = f.op[0]
      f.span[0] == 0 || (h != :function && h != :global && h != :data) || seen[name_at(f, 1)]
    end
  end

  # vtable_roots of pathb-ir-opt.rb: a vtable whose class has a function of external linkage here
  def vtable_root?(name, prefixes)
    return false unless name.start_with?("_ZTV") && !name.start_with?("_ZTVZ")

    inner = name.byteslice(4, name.bytesize - 4)
    inner = inner.byteslice(1, inner.bytesize - 2) if inner.start_with?("N") && inner.end_with?("E")
    a = "_ZN" + inner
    b = "_ZNK" + inner
    prefixes.any? { |fn, _| fn.start_with?(a) || fn.start_with?(b) }
  end
end

# What a node costs (NODE_WEIGHT of pathb-ir-opt.rb); any other head is 1. A load, a store and a call have rules of their own.
FLAT_WEIGHT = {
  function: 0, slot: 0, params: 0, param: 0, "noalias-ro": 0, ret: 0, weak: 0, const: 0, type: 0,
  ptr: 0, volatile: 0, struct: 0, array: 0, union: 0, enum: 0, func: 0,
  block: 0, then: 0, else: 0, body: 0, step: 0, let: 0, eval: 0, addr: 0, offset: 0, bitcast: 0,
  sret: 0, byval: 0, nonnull: 0, return: 0,
  decl: 0, "scope-end": 0, "life-start": 0, "life-end": 0, loc: 0,
  call: 4, if: 2, switch: 2, loop: 3, break: 1, continue: 1
}.freeze

FLAT_HEADER = { ret: true, params: true, slot: true, static: true, weak: true, constructor: true, destructor: true, noinline: true,
                used: true, section: true, "always-inline": true, unchecked: true, system: true, "user-system": true }.freeze

FLAT_SIZES = { bool: "1", char: "1", signed_char: "1", unsigned_char: "1", short: "2", unsigned_short: "2", int: "4",
               unsigned_int: "4", float: "4", long: "8", unsigned_long: "8", long_long: "8", unsigned_long_long: "8",
               double: "8" }.freeze

FLAT_NOTHROW = %w[memcpy memmove memset memcmp memchr strlen strcmp strncmp strchr strrchr strstr strcpy strncpy
                  malloc calloc realloc free snprintf vsnprintf printf fprintf puts fputs fwrite fflush getenv
                  pthread_mutex_lock pthread_mutex_unlock pthread_mutex_trylock pthread_self __errno_location
                  clock_gettime _setjmp setjmp _mm_pause
                  abort _exit __assert_fail __assert_perror_fail __stack_chk_fail _ZSt21__glibcxx_assert_failPKciS0_S0_ _ZSt9terminatev
                  _ZdlPv _ZdlPvm _ZdaPv _ZdaPvm _ZdlPvSt11align_val_t _ZdlPvmSt11align_val_t _ZdaPvSt11align_val_t
                  _ZdaPvmSt11align_val_t].freeze

# What the passes share: questions about a form's nodes.
class FlatPass
  def initialize(ir)
    @ir = ir
  end

  # Whether the atom at i of f is of a kind.
  def kind?(f, i, kind)
    return false if i < 0 || f.span[i] != 0

    a = f.op[i]
    a.is_a?(Integer) && a >= 0 && @ir.kinds[a] == kind
  end

  def local?(f, i)
    kind?(f, i, FlatIR::LOCAL)
  end

  # scalar_size_of of the type at i, as text, or nil
  def scalar_size(f, i)
    if f.span[i] == 0
      FLAT_SIZES[f.op[i]]
    elsif f.op[i] == :ptr
      "8"
    elsif f.op[i] == :const && f.children(i).length == 1
      scalar_size(f, i + 1)
    end
  end

  # Whether a function that the module does not define lets no exception out (nothrow_extern?), by its name's number
  def nothrow?(s)
    known = @ir.nothrow
    r = known[s]
    return r unless r.nil?

    name = @ir.texts[s]
    known[s] = name.start_with?("__atomic_") || FLAT_NOTHROW.include?(name) ||
               (name.start_with?("_Z") && (name.end_with?("D0Ev") || name.end_with?("D1Ev") || name.end_with?("D2Ev")))
  end

  # Whether nothing in f can throw, by itself (quiet_leaf?)
  def quiet_leaf?(f)
    op = f.op
    i = 2
    n = op.length
    while i < n
      a = op[i]
      if a.is_a?(Symbol)
        if a == :call && f.span[i] > 0
          c = f.child(i, 1)
          return false unless kind?(f, c, FlatIR::FUNC) && nothrow?(@ir.syms[op[c]])
        elsif a != :"eh-noexcept"
          s = a.name
          return false if s.start_with?("eh-") || s.start_with?("throw")
        end
      end
      i += 1
    end
    true
  end

  # The functions of forms by the number of their name (the last one of a name)
  def functions(forms)
    defs = []
    forms.each { |f| defs[@ir.syms[f.op[1]]] = f if f.form?(0, :function) }
    defs
  end

  # Whether the slot at c of f is an EH frame: a struct "__C..." of 200 bytes or more
  def eh_frame?(f, c)
    return false unless f.form?(c, :slot)

    t = f.child(c, 1)
    return false unless f.form?(t, :struct) && f.span[t] > 1 && @ir.atom_text(f.op[t + 1]).start_with?("\"__C")

    s = f.child(c, 2)
    s >= 0 && @ir.atom_text(f.op[s]).to_i >= 200
  end

  def eh_frames(f)
    f.children(0, 1).select { |c| eh_frame?(f, c) }
  end

  # The functions that can let an exception out (throwing_functions): the number of a name -> true
  def throwing(forms, defs)
    syms = @ir.syms
    bad = []
    callers = []
    work = []
    forms.each do |f|
      next unless f.form?(0, :function)

      s = syms[f.op[1]]
      next if !defs[s].equal?(f) || guarded?(f)

      op = f.op
      span = f.span
      risky = false
      i = 2
      n = op.length
      while i < n
        if op[i] == :call && span[i] > 0
          c = f.child(i, 1)
          if kind?(f, c, FlatIR::FUNC)
            g = syms[op[c]]
            if defs[g]
              list = callers[g]
              if list.nil?
                callers[g] = [s]
              elsif list.last != s
                list << s
              end
            elsif !nothrow?(g)
              risky = true
            end
          else
            risky = true
          end
        end
        i += 1
      end
      if risky
        bad[s] = true
        work << s
      end
    end
    until work.empty?
      list = callers[work.pop]
      next if list.nil?

      list.each do |s|
        next if bad[s]

        bad[s] = true
        work << s
      end
    end
    bad
  end

  # guarded_function?: the kind byte 6 is stored in the function's first EH frame
  def guarded?(f)
    kids = f.children(0, 1)
    frame = kids.find { |c| eh_frame?(f, c) }
    return false if frame.nil?

    slot = @ir.local_of(f.op[frame + 1])
    regs = {}
    kids.each do |c|
      next unless f.form?(c, :let)

      v = f.child(c, 2)
      next unless f.form?(v, :offset) && f.op[v + 1] == slot

      k = f.child(v, 1)
      regs[f.op[c + 1]] = true if k >= 0 && f.span[k] == 0 && @ir.atom_text(f.op[k]) == "8"
    end
    return false if regs.empty?

    kids.any? do |c|
      next false unless f.form?(c, :store)

      a = f.child(c, 1)
      v = f.child(c, 2)
      next false unless a >= 0 && f.span[a] == 0 && regs[f.op[a]] && f.form?(v, :const)

      k = f.child(v, 1)
      k >= 0 && f.span[k] == 0 && @ir.atom_text(f.op[k]) == "6"
    end
  end
end

# The facts of a function's header, which no inlining changes
class FlatHead
  attr_accessor :always, :section, :noinline, :weak_attr, :inline, :ctor, :once_ok
end

# The facts of a function that a walk of its body gives
class FlatBody
  attr_accessor :asm, :refused
end

# Forms under construction: atom, open and close, or whole copies.
class FlatBuf
  attr_reader :op, :span

  def initialize
    @op = []
    @span = []
  end

  def atom(a)
    @op << a
    @span << 0
  end

  # Opens a form; its index is what close takes.
  def open(h)
    @op << h
    @span << 1
    @op.length - 1
  end

  def close(i)
    @span[i] = @op.length - i
  end

  # (h a)
  def pair(h, a)
    @op << h << a
    @span << 2 << 0
  end

  # The node at i of the arrays op and span
  def copy(op, span, i)
    n = span[i]
    if n == 0
      @op << op[i]
      @span << 0
    else
      @op.concat(op[i, n])
      @span.concat(span[i, n])
    end
  end

  def concat(b)
    @op.concat(b.op)
    @span.concat(b.span)
  end

  # Empties it for its next use: a buffer that is written again and again is one buffer that has grown, not garbage each time.
  def reset
    @op.clear
    @span.clear
    self
  end

  # What it holds, in arrays of its size
  def form
    FlatForm.new(@op.dup, @span.dup)
  end
end

# A callee made ready for its copies (callee_info of pathb-ir-opt.rb). In a template (a FlatBuf) what a copy replaces is a negative
# Integer, -(4 * i + kind) - 1:
#   kind 0  a register: the copy's i-th new one
#   kind 1  the i-th parameter: the argument (an atom or a form)
#   kind 2  the i-th slot, as $"x"
#   kind 3  the i-th label: its name with the copy's suffix
class FlatInfo
  attr_accessor :ret_type, :params, :slots, :codes, :regs, :labels, :body, :early, :deep, :ret, :ret_regs, :stmts,
                :early_dest, :early_plain, :early_regs, :eh, :pads, :types, :noexcept, :sel, :pad_regs
end

# --inline (inline_pass of pathb-ir-opt.rb). The order in which calls are visited, the numbers the copies take and the bookkeeping of
# the size limits are those of that file: its comments say why. The rounds here visit only the calls a function has (sites), and
# keep the facts of a rewritten function from the pieces that changed.
class FlatInline < FlatPass
  attr_accessor :max_callee, :max_growth, :max_plain_growth, :max_caller, :big_caller, :tiers, :tiny, :scope_facts, :max_depth
  # --unit-budgets and --drop-imported: the number of a function's name -> its unit (1 more than the file's), -1 for a copy
  # of another unit's function, 0 for a function that several units have; nil without either. shares: the number of such a
  # function's name -> its units. budgets: the growth budget is each unit's own.
  attr_accessor :units, :shares, :budgets
  # jobs: the lanes the functions are walked by before the first round (FlatLanes)
  attr_accessor :jobs

  def initialize(ir)
    super(ir)
    @jobs = 1
    @acc = [0, 0]
    @max_callee = 150
    @max_growth = 2.0
    @max_plain_growth = 0.0
    @max_caller = 0
    @big_caller = 0
    @units = nil
    @shares = []
    @budgets = false
    @unit = 0
    @local_only = false
    @tiers = [16, 40]
    @tiny = 16
    @scope_facts = false
    @max_depth = 4
    @out_buf = FlatBuf.new      # the buffers of a visit, kept for the next one: the caller, one copy, the hoisted slots, and the
    @copy_buf = FlatBuf.new     # caller with its slots or its tables
    @hoist_buf = FlatBuf.new
    @last_buf = FlatBuf.new
    @fns = []        # the number of a name -> the function
    @cycles = []     # the number of a name -> whether that function is in a call cycle
    @k = 0           # the copies made
    @once = []
    @a0 = ir.atom("0")
    @a1 = ir.atom("1")
    @a8 = ir.atom("8")
    @printf = ir.number_of("printf")
  end

  # ---- the facts of a function ----

  # Walks the nodes from i to stop: adds to @count and @cost, and to the references refs and the call sites sites.
  def scan(op, span, i, stop, refs, sites)
    acc = @acc
    acc[0] = 0
    acc[1] = 0
    scan_into(op, span, i, stop, refs, sites, acc)
    @count += acc[0]
    @cost += acc[1]
  end

  # The same, with the count and the cost added to acc[0] and acc[1]: it writes nothing of the pass, so lanes may run it.
  def scan_into(op, span, i, stop, refs, sites, acc)
    kinds = @ir.kinds
    syms = @ir.syms
    fns = @fns
    weight = FLAT_WEIGHT
    count = 0
    cost = 0
    while i < stop
      a = op[i]
      if span[i] == 0
        refs << syms[a] if a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::FUNC
        i += 1
        next
      end
      if a == :loc    # a location is no node and costs nothing
        e = i + span[i]
        i += 1
        while i < e
          a = op[i]
          refs << syms[a] if a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::FUNC
          i += 1
        end
        next
      end
      count += 1
      if a == :load || a == :store || a == :call
        # the second operand
        j = i + 1
        e = i + span[i]
        j += span[j] == 0 ? 1 : span[j] if j < e
        t = j < e && span[j] == 0 ? op[j] : nil
        kind = t.is_a?(Integer) && t >= 0 ? kinds[t] : FlatIR::OTHER
        if a == :call
          cost += kind == FlatIR::FUNC ? 4 : 6    # 6: an indirect call
        elsif kind != FlatIR::LOCAL && kind != FlatIR::EH_TOP
          cost += 1    # (a local slot is a register after promotion)
        end
      else
        cost += (weight[a] || 1)
        if a == :let || a == :eval
          c = i + 1
          if a == :let    # (let DEST TYPE CALL)
            e = i + span[i]
            c += span[c] == 0 ? 1 : span[c] if c < e
            c += span[c] == 0 ? 1 : span[c] if c < e
            c = i if c >= e
          end
          if op[c] == :call && span[c] > 0
            j = c + 1
            e = c + span[c]
            j += span[j] == 0 ? 1 : span[j] if j < e
            if j < e
              t = op[j]
              sites << i << c << syms[t] if t.is_a?(Integer) && t >= 0 && span[j] == 0 && kinds[t] == FlatIR::FUNC && fns[syms[t]]
            end
          end
        end
      end
      i += 1
    end
    acc[0] += count
    acc[1] += cost
  end

  # What the first round needs of each of forms[from...to], by one walk that writes nothing shared (a lane's work): the
  # references, the call sites, the count, the cost, the largest register, the functions it calls directly (nil for what
  # is no function) and what body_facts reads in the body.
  def walk_range(forms, from, to)
    out = []
    k = from
    while k < to
      f = forms[k]
      k += 1
      acc = [0, 0]
      refs = []
      sites = []
      scan_into(f.op, f.span, 0, f.op.length, refs, sites, acc)
      top = 0
      callees = nil
      walked = nil
      if f.sym
        top = top_register(f)
        callees = direct_callees(f)
        walked = walk_body(f)
      end
      out << [refs, sites, acc[0], acc[1], top, callees, walked]
    end
    out
  end

  def top_register(f)
    low = -1    # the largest register is the smallest op
    f.op.each { |a| low = a if a.is_a?(Integer) && a < low }
    low == -1 ? 0 : -low - 1
  end

  # The facts of f, from a walk of it.
  def scan_form(f)
    @count = 0
    @cost = 0
    f.refs = []
    f.sites = []
    scan(f.op, f.span, 0, f.op.length, f.refs, f.sites)
    f.count = @count
    f.cost = @cost
  end

  def head_facts(f)
    h = f.head_facts
    return h if h

    h = f.head_facts = FlatHead.new
    static = false
    f.children(0, 1).each do |c|
      next if f.span[c] == 0

      case f.op[c]
      when :static then static = true if f.span[c] == 1
      when :"always-inline" then h.always = true
      when :noinline then h.noinline = true
      when :section then h.section = f.op[c + 1] if h.section.nil?
      when :constructor, :destructor then h.ctor = true
      when :weak
        if f.children(c).length == 1 then h.weak_attr = true
        else h.inline = true   # a C++ inline function or an instance of a template (--max-plain-growth)
        end
      end
    end
    h.once_ok = static && !flat_external_root?(f)
    h
  end

  # The statements at the indexes list with a (block ...) at the end replaced by its own, repeatedly (splice_tail_blocks).
  def splice(f, list)
    while list.length > 0 && f.form?(list.last, :block)
      list = list[0, list.length - 1] + f.children(list.last)
    end
    list
  end

  def empty_body?(f)
    f.children(0, 1).all? do |c|
      h = f.span[c] == 0 ? nil : f.op[c]
      FLAT_HEADER[h] || (h == :store && local?(f, f.child(c, 1))) || (h == :return && f.span[c] == 1)
    end
  end

  # The part of refusal that the form decides (form_refusal), and whether an asm operand needs a constant (asm_needs_constant?)
  def body_facts(f)
    b = f.body_facts
    return b if b

    b = f.body_facts = FlatBody.new
    w = f.walked || walk_body(f)
    b.asm = true if w[2]
    h = head_facts(f)
    b.refused = w[0] || @cycles[f.sym] || h.ctor || h.weak_attr || (h.noinline && !empty_body?(f)) || signature_refused?(f, w[1])
    b
  end

  # What body_facts reads in the body of f: whether it asks for its frame or names printf or itself, its returns, and whether an
  # asm operand needs a constant.
  def walk_body(f)
    op = f.op
    span = f.span
    syms = @ir.syms
    kinds = @ir.kinds
    printf = @printf
    own = f.sym
    flag = false     # its frame, or printf or the function itself named
    asm = false
    rets = 0
    i = 2
    n = op.length
    while i < n
      a = op[i]
      if span[i] == 0
        if a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::FUNC && (syms[a] == printf || syms[a] == own)
          flag = true
        end
      elsif a == :return
        rets += 1
      elsif a == :retaddr || a == :frameaddr || a == :sp
        flag = true
      elsif a == :opnd
        asm = true if span[i] > 1 && span[i + 1] == 0 && (op[i + 1] == :immv || op[i + 1] == :symv)
      end
      i += 1
    end
    [flag, rets, asm]
  end

  def signature_refused?(f, rets)
    body = f.children(0, 1)
    params = body.find { |c| f.form?(c, :params) }
    if params
      f.children(params).each do |p|
        return true if f.form?(p, :ellipsis)
        return true if f.form?(p, :param) && f.form?(f.child(p, 2), :struct)
      end
    end
    ret = body.find { |c| f.form?(c, :ret) }
    t = ret ? ret + 1 : -1
    return true if f.form?(t, :struct) || f.form?(t, :array)

    tail = splice(f, body).last
    return false if rets == 0 || (rets == 1 && tail && f.form?(tail, :return))
    return false if ret.nil? || f.op[t] == :void && f.span[t] == 0

    scalar_size(f, t).nil?
  end

  def refused?(f)
    if @max_callee > 0 && f.cost > @max_callee
      return true if !head_facts(f).always && !@once[f.sym] && !body_facts(f).asm
    end
    body_facts(f).refused
  end

  # ---- call cycles ----

  # The numbers of the functions that f calls directly (cycle_functions of pathb-ir-opt.rb: an address that is only taken is
  # no call).
  def direct_callees(f)
    op = f.op
    span = f.span
    syms = @ir.syms
    kinds = @ir.kinds
    fns = @fns
    found = {}
    i = 0
    n = op.length
    while i < n
      if op[i] == :call && span[i] > 0
        j = i + 1
        e = i + span[i]
        j += span[j] == 0 ? 1 : span[j] if j < e
        if j < e && span[j] == 0
          t = op[j]
          found[syms[t]] = true if t.is_a?(Integer) && t >= 0 && kinds[t] == FlatIR::FUNC && fns[syms[t]]
        end
      end
      i += 1
    end
    found.keys
  end

  # Marks in @cycles the functions that are reachable from their own callees: Tarjan's strongly connected components, with its
  # own stack (call chains are long).
  def find_cycles(forms, walks = nil)
    refs = []
    if walks
      forms.each_with_index { |f, k| refs[f.sym] = walks[k][5] if f.sym }
    else
      forms.each { |f| refs[f.sym] = direct_callees(f) if f.sym }
    end
    index = []
    low = []
    path = []
    on_path = []
    count = 0
    forms.each do |f|
      root = f.sym
      next if root.nil? || index[root]

      index[root] = low[root] = count
      count += 1
      path << root
      on_path[root] = true
      work = [[root, 0]]
      until work.empty?
        frame = work.last
        v = frame[0]
        w = refs[v][frame[1]]
        if w
          frame[1] += 1
          if !index[w]
            index[w] = low[w] = count
            count += 1
            path << w
            on_path[w] = true
            work << [w, 0]
          elsif on_path[w] && index[w] < low[v]
            low[v] = index[w]
          end
          next
        end
        work.pop
        low[work.last[0]] = low[v] if !work.empty? && low[v] < low[work.last[0]]
        next unless low[v] == index[v]

        members = []
        loop do
          m = path.pop
          on_path[m] = false
          members << m
          break if m == v
        end
        members.each { |m| @cycles[m] = true } if members.length > 1 || refs[v].include?(v)
      end
    end
  end

  # ---- a callee's templates ----

  def code(i, kind)
    -(4 * i + kind) - 1
  end

  # The node at i of f, appended to out as a template: codes maps what a copy replaces, and gets the registers met (a new one
  # takes the number @regs).
  def template(f, i, codes, labels, out)
    op = f.op
    span = f.span
    stop = i + (span[i] == 0 ? 1 : span[i])
    asm = nil     # the labels of an asm-block: the names its template uses keep their spelling
    while i < stop
      a = op[i]
      n = span[i]
      if n != 0
        if a == :"asm-block"
          asm ||= {}
          f.children(i).each { |c| asm[c] = true if f.form?(c, :label) }
        elsif (a == :label || a == :goto) && n == 2 && kind?(f, i + 1, FlatIR::STRING) && !(asm && asm[i])
          l = labels.index(op[i + 1])
          if l.nil?
            l = labels.length
            labels << op[i + 1]
          end
          out.op << a << code(l, 3)
          out.span << 2 << 0
          i += 2
          next
        end
        if asm && asm[i]
          out.copy(op, span, i)
          i += n
          next
        end
      elsif a.is_a?(Integer)
        c = codes[a]
        if c.nil? && a < 0
          c = code(@regs, 0)
          @regs += 1
          codes[a] = c
        end
        a = c if c
      end
      out.op << a
      out.span << n
      i += 1
    end
  end

  def info(f)
    return f.info if f.info

    r = f.info = FlatInfo.new
    ir = @ir
    top = f.children(0, 1)
    r.ret_type = top.find { |c| f.form?(c, :ret) } + 1
    r.params = f.children(top.find { |c| f.form?(c, :params) })
    r.slots = top.select { |c| f.form?(c, :slot) }
    r.pads = top.select { |c| f.form?(c, :"eh-pad") }
    types = top.find { |c| f.form?(c, :"eh-types") }
    r.types = types ? f.children(types) : []
    r.noexcept = top.any? { |c| f.form?(c, :"eh-noexcept") } && !quiet_leaf?(f)
    r.eh = r.pads.length > 0 || r.types.length > 0 || r.noexcept
    codes = r.codes = {}
    r.params.each_with_index { |p, i| codes[f.op[p + 1]] = code(i, 1) }
    r.slots.each_with_index do |s, i|
      codes[ir.local_of(f.op[s + 1])] = code(i, 2)
    end
    r.sel = codes[ir.atom("$\"eh.sel\"")]
    r.labels = []
    stmts = splice(f, top.reject do |c|
      h = f.span[c] == 0 ? nil : f.op[c]
      FLAT_HEADER[h] || h == :"eh-pad" || h == :"eh-types" || h == :"eh-noexcept"
    end)
    rets = 0
    stmts.each { |c| rets += count_returns(f, c) }
    tail = stmts.length > 0 && f.form?(stmts.last, :return)
    r.early = rets > (tail ? 1 : 0)
    ret = nil
    if !r.early && tail
      ret = f.span[stmts.last] > 1 ? stmts.last + 1 : nil
      stmts = stmts[0, stmts.length - 1]
    end
    @regs = 0
    r.body = FlatBuf.new
    stmts.each { |c| template(f, c, codes, r.labels, r.body) }
    r.regs = @regs
    if ret
      r.ret = FlatBuf.new
      template(f, ret, codes, r.labels, r.ret)
    end
    r.ret_regs = @regs - r.regs
    r.pad_regs = @regs
    r
  end

  def count_returns(f, i)
    op = f.op
    span = f.span
    stop = i + span[i]
    n = 0
    while i < stop
      n += 1 if op[i] == :return && span[i] > 0
      i += 1
    end
    n
  end

  # The template of an early-returning callee, for a call with a destination or without: (loop (body STMTS... (break)) (step)), where
  # each return stores its operand to the result slot and breaks (early_returns). The slots after the callee's own are the result
  # and the done flag; the registers of the tests come after the callee's own.
  def early_template(f, r, dest)
    t = dest ? r.early_dest : r.early_plain
    return t if t

    out = FlatBuf.new
    @regs = r.regs
    @deep = false
    loop_at = out.open(:loop)
    body_at = out.open(:body)
    rt = r.ret_type
    rt += 1 while f.form?(rt, :const) && f.children(rt).length == 1
    i = 0
    src = r.body
    n = src.op.length
    while i < n
      early_child(f, src, i, rt, dest ? code(r.slots.length, 2) : nil, code(r.slots.length + 1, 2), false, out)
      i += src.span[i] == 0 ? 1 : src.span[i]
    end
    out.close(out.open(:break))
    out.close(body_at)
    out.close(out.open(:step))
    out.close(loop_at)
    r.deep = @deep
    r.early_regs = @regs
    if dest then r.early_dest = out else r.early_plain = out end
    out
  end

  # The node at i and, after a loop or switch with a return in it, the test of the done flag. Whether it holds a return inside a loop.
  def early_child(f, src, i, rt, rslot, dslot, inside, out)
    if src.span[i] == 0
      out.atom(src.op[i])
      return false
    end
    h = src.op[i]
    if h == :return
      value = rslot && src.span[i] > 1
      block = value || inside ? out.open(:block) : -1
      if value
        at = out.open(:store)
        out.copy(f.op, f.span, rt)
        out.atom(rslot)
        out.copy(src.op, src.span, i + 1)
        out.close(at)
      end
      if inside
        store_flag(out, dslot, @a1)
        @deep = true
      end
      out.close(out.open(:break))
      out.close(block) if block >= 0
      return inside
    end
    nested = h == :loop || h == :switch
    deep = false
    at = out.open(h)
    j = i + 1
    stop = i + src.span[i]
    while j < stop
      deep = true if early_child(f, src, j, rt, rslot, dslot, inside || nested, out)
      j += src.span[j] == 0 ? 1 : src.span[j]
    end
    out.close(at)
    if deep && nested
      t = code(@regs, 0)
      @regs += 1
      at = out.open(:let)
      out.atom(t)
      out.atom(:bool)
      ld = out.open(:load)
      out.atom(:bool)
      out.atom(dslot)
      out.close(ld)
      out.close(at)
      at = out.open(:if)
      out.atom(t)
      th = out.open(:then)
      out.close(out.open(:break))
      out.close(th)
      out.close(at)
    end
    deep
  end

  # (store bool SLOT (const bool V))
  def store_flag(out, slot, v)
    at = out.open(:store)
    out.atom(:bool)
    out.atom(slot)
    c = out.open(:const)
    out.atom(:bool)
    out.atom(v)
    out.close(c)
    out.close(at)
  end

  # ---- a copy ----

  # A new name of copy @k: the text of the name sym with a suffix, as "x" (the atom before the one returned) and $"x"
  def copy_name(text)
    s = "\"" + text + ".i" + @k.to_s + "\""
    @ir.add_name(s, FlatIR::STRING, -1)
    @ir.add_name("$" + s, FlatIR::LOCAL, -1)
  end

  # The template t with what this copy puts for its codes, appended to @out.
  def emit(t)
    top = t.op
    tspan = t.span
    op = @out.op
    n = top.length
    if @arg_forms
      emit_forms(top, tspan)
      return
    end
    base = @base
    args = @args
    slots = @slots
    i = 0
    while i < n
      a = top[i]
      if a.is_a?(Integer) && a < 0
        v = -a - 1
        k = v & 3
        if k == 0 then a = -(base + (v >> 2)) - 1
        elsif k == 1 then a = args[v >> 2]
        elsif k == 2 then a = slots[v >> 2]
        else a = label(v >> 2)
        end
      end
      op << a
      i += 1
    end
    @out.span.concat(tspan)
  end

  # emit where an argument is a form: the spans of the forms around it change.
  def emit_forms(top, tspan)
    op = @out.op
    span = @out.span
    ends = []     # the open forms: where each ends in the template, and its index in the copy
    i = 0
    n = top.length
    while i < n
      while ends.length > 0 && ends[ends.length - 2] == i
        at = ends.pop
        ends.pop
        span[at] = op.length - at
      end
      a = top[i]
      s = tspan[i]
      if s != 0
        ends << i + s << op.length
        op << a
        span << s
      elsif a.is_a?(Integer) && a < 0
        v = -a - 1
        k = v & 3
        if k == 1 && @arg_at[v >> 2] >= 0
          @out.copy(@from.op, @from.span, @arg_at[v >> 2])
        else
          op << (k == 0 ? -(@base + (v >> 2)) - 1 : (k == 1 ? @args[v >> 2] : (k == 2 ? @slots[v >> 2] : label(v >> 2))))
          span << 0
        end
      else
        op << a
        span << 0
      end
      i += 1
    end
    while ends.length > 0
      at = ends.pop
      ends.pop
      span[at] = op.length - at
    end
  end

  def label(i)
    @labels[i] ||= label_name(@info.labels[i])
  end

  def label_name(a)
    @ir.add_name("\"" + @ir.unquoted(a) + ".i" + @k.to_s + "\"", FlatIR::STRING, -1)
  end

  def same_node?(f, i, g, j)
    n = f.span[i]
    return false if n != g.span[j]

    n = 1 if n == 0
    a = f.op
    b = g.op
    s = f.span
    t = g.span
    while n > 0
      return false if a[i] != b[j] || s[i] != t[j]

      i += 1
      j += 1
      n -= 1
    end
    true
  end

  # Whether the limits let a call of g be expanded here (the first half of expand_call). Most calls stop at this.
  def wanted?(g)
    return false if refused?(g)

    h = head_facts(g)
    return false if h.section && h.section != @section

    return false if @max_caller > 0 && @caller_size + g.cost > @max_caller
    # the first phase takes only the calls inside a unit (run)
    if @local_only
      u = @units[g.sym] || 0
      return false if u != @unit && u != 0
    end
    # --big-caller: a caller over it takes only tiny callees and those that must be inlined (pathb-ir-opt.rb, $inline_big_caller)
    return false if @big_caller > 0 && @caller_size > @big_caller && g.cost > @tiny && !h.always && !body_facts(g).asm

    @caller_size += g.cost if @max_caller > 0 || @big_caller > 0
    return false if (@over || (@over_plain && !h.inline)) && @tiny > 0 && g.cost > @tiny && !h.always && !@once[g.sym] && !body_facts(g).asm
    @cap.nil? || g.cost <= @cap
  end

  # The call at index c (of the statement at index s) of @from, of the function g: the copy is appended to @out and its slots to
  # @hoist. False when the call stays, for its form (the rest of expand_call).
  def expand(s, c, g)
    r = info(g)
    f = @from
    return false unless same_node?(f, c + 1, g, r.ret_type)

    dest = f.op[s] == :let ? s + 1 : -1
    return false if dest >= 0 && g.op[r.ret_type] == :void && g.span[r.ret_type] == 0

    args = f.children(c, 2)
    return false unless args.length == r.params.length

    @k += 1
    @info = r
    @args = []
    @arg_at = []
    @arg_forms = false
    @labels = []
    @slots = []
    pre = nil
    byval = nil
    ok = true
    r.params.each_with_index do |p, i|
      if g.children(p, 3).any? { |x| g.form?(x, :"hidden-result") }
        ok = false
        break
      end
      at = args[i]
      t = g.child(p, 2)
      if g.form?(p, :sret)
        unless f.form?(at, :sret)
          ok = false
          break
        end
        at = f.child(at, 1)
      elsif g.form?(t, :byval)
        raise FlatUnsupported, "a byval parameter without its size" if g.child(t, 2) < 0

        at = f.child(at, 1) if f.form?(at, :byval)
        name = copy_name(@ir.unquoted(g.op[p + 2]) + ".byval" + i.to_s)
        reg = -@next - 1
        @next += 1
        pre ||= FlatBuf.new
        byval ||= []
        byval << name << t
        byval_copy(pre, g, t, name, reg, at)
        @args << reg
        @arg_at << -1
        next
      end
      if f.span[at] == 0
        @args << f.op[at]
        @arg_at << -1
      else
        @args << nil
        @arg_at << at
        @arg_forms = true
      end
    end
    return false unless ok
    return false if dest >= 0 && !r.early && r.ret.nil?

    hoisted = []    # the names of the slots, as $"x"
    r.slots.each do |x|
      name = copy_name(@ir.unquoted(g.op[x + 1]))
      @slots << name
      hoisted << name
      at = @hoist.open(:slot)
      @hoist.atom(name - 1)
      g.children(x, 1).each { |y| @hoist.copy(g.op, g.span, y) }
      @hoist.close(at)
    end
    if byval
      i = 0
      while i < byval.length
        hoisted << byval[i]
        t = byval[i + 1]
        at = @hoist.open(:slot)
        @hoist.atom(byval[i] - 1)
        3.times { |x| @hoist.copy(g.op, g.span, g.child(t, x)) }
        @hoist.close(at)
        i += 2
      end
    end
    body = r.early ? early_template(g, r, dest >= 0) : r.body
    rt = -1
    if r.early
      # (the result slot's name and then the done flag's: early_template numbers them so; the done slot is hoisted first)
      @slots << (dest >= 0 ? copy_name("inl.ret") : nil)
      if r.deep
        @slots << copy_name("inl.done")
        hoisted << @slots.last
        hoist_scalar(@slots.last, :bool, @a1)
      end
      if dest >= 0
        rt = r.ret_type
        rt += 1 while g.form?(rt, :const) && g.children(rt).length == 1
        name = @slots[r.slots.length]
        hoisted << name
        size = @ir.atom(scalar_size(g, rt).to_s)
        at = @hoist.open(:slot)
        @hoist.atom(name - 1)
        @hoist.copy(g.op, g.span, rt)
        @hoist.atom(size)
        @hoist.atom(size)
        @hoist.close(at)
      end
    end
    out = @out
    hoisted.each { |x| out.pair(:"life-start", x) } if @scope_facts
    zero = r.eh ? eh_begin(g, r) : nil
    start = out.op.length
    out.concat(pre) if pre
    store_flag(out, @slots.last, @a0) if r.early && r.deep
    @base = @next
    emit(body)
    @next += r.early ? r.early_regs : r.regs
    if dest >= 0
      at = out.open(:let)
      out.copy(f.op, f.span, dest)
      out.copy(f.op, f.span, f.child(s, 1))
      if r.early
        ld = out.open(:load)
        out.copy(g.op, g.span, rt)
        out.atom(@slots[r.slots.length])
        out.close(ld)
      else
        emit(r.ret)
        @next += r.ret_regs
      end
      out.close(at)
    end
    eh_finish(g, r, zero, start, dest >= 0) if zero
    if @scope_facts
      i = hoisted.length - 1
      while i >= 0
        out.pair(:"life-end", hoisted[i])
        i -= 1
      end
    end
    true
  end

  def hoist_scalar(name, type, size)
    at = @hoist.open(:slot)
    @hoist.atom(name - 1)
    @hoist.atom(type)
    @hoist.atom(size)
    @hoist.atom(size)
    @hoist.close(at)
  end

  # (let REG (ptr T) (offset NAME 0)) (copy SIZE NAME ARG ALIGN), of the type (byval T SIZE ALIGN) at t of g
  def byval_copy(out, g, t, name, reg, arg)
    at = out.open(:let)
    out.atom(reg)
    p = out.open(:ptr)
    out.copy(g.op, g.span, t + 1)
    out.close(p)
    o = out.open(:offset)
    out.atom(name)
    out.atom(@a0)
    out.close(o)
    out.close(at)
    at = out.open(:copy)
    out.copy(g.op, g.span, g.child(t, 1))
    out.atom(name)
    out.copy(@from.op, @from.span, arg)
    out.copy(g.op, g.span, g.child(t, 2))
    out.close(at)
  end

  # ---- a callee with exception tables (eh_inline) ----

  def number(k)
    @ir.atom(k.to_s)
  end

  # The number of the type id (a node of g at i) in the caller's table, which gets it when it has none
  def type_id(g, i)
    n = g.span[i] == 0 ? 1 : g.span[i]
    op = g.op[i, n]
    span = g.span[i, n]
    j = 0
    while j < @types.length
      return j + 1 if @types[j].op == op && @types[j].span == span

      j += 1
    end
    @types << FlatForm.new(op, span)
    @types.length
  end

  # The start of the copy, and the state its state 0 is: [head, number]
  def eh_begin(g, r)
    kk = number(@k)
    @tids = {}
    r.types.each_with_index { |t, i| @tids[number(i + 1)] = number(type_id(g, t)) }
    @pad_ids = {}
    r.pads.each { |p| @pad_ids[g.op[p + 1]] = number(@next_pad += 1) }
    zero = [:"eh-state-outer", kk]
    if r.noexcept
      # a pad that catches everything and calls std::terminate
      t = number(@next_pad += 1)
      lbl = @ir.atom("\"eh.t." + @k.to_s + "\"")
      j = 0
      j += 1 while j < @types.length && !(@types[j].span[0] == 0 && @types[j].op[0] == @a0)
      @types << FlatForm.new([@a0], [0]) if j == @types.length
      b = FlatBuf.new
      at = b.open(:"eh-pad")
      b.atom(t)
      b.atom(@a1)
      l = b.open(nil)
      b.atom(number(j + 1))
      b.close(l)
      b.pair(:goto, lbl)
      b.pair(:label, lbl)
      e = b.open(:eval)
      c = b.open(:call)
      b.atom(:void)
      b.atom(@ir.atom("&\"_ZSt9terminatev\""))
      b.close(c)
      b.close(e)
      b.close(b.open(:unreachable))
      b.close(at)
      @pads << b
      zero = [:"eh-state", t]
    end
    @out.pair(:"eh-inline-begin", kk)
    @out.pair(zero[0], zero[1]) if r.noexcept
    zero
  end

  def eh_finish(g, r, zero, start, dest)
    @eh_changed = true
    @suffix = {}
    renumber(@out.op, @out.span, start, @out.op.length, zero)
    @out.pair(:"eh-inline-end", number(@k))
    return if r.pads.empty?

    # the registers a pad names: the copy's, when the statements have them; else a new one
    codes = r.codes
    known = r.regs + (dest ? r.ret_regs : 0)
    fresh = {}
    sel = r.sel ? @slots[(-r.sel - 1) >> 2] : nil
    r.pads.each do |p|
      b = FlatBuf.new
      at = b.open(:"eh-pad")
      b.atom(@pad_ids[g.op[p + 1]])
      kids = g.children(p, 1)
      q = FlatBuf.new
      starts = kids.map do |c|
        x = q.op.length
        copy_pad(g, c, codes, known, fresh, q)
        x
      end
      renumber(q.op, q.span, 0, q.op.length, zero)
      # the list of type ids
      l = starts[1]
      e = l + q.span[l]
      j = l + 1
      while j < e
        q.op[j] = @tids[q.op[j]] || q.op[j]
        j += 1
      end
      b.copy(q.op, q.span, starts[0])
      b.copy(q.op, q.span, l)
      own = starts.length > 2 && q.op[starts[2]] == :"eh-outer" && q.span[starts[2]] > 0
      b.pair(:"eh-outer", number(@k)) unless own
      @need_slots = true unless own
      starts.drop(2).each do |x|
        if own then b.copy(q.op, q.span, x)
        else resumes(q, x, sel, b)
        end
      end
      b.close(at)
      @pads << b
    end
  end

  # subst of a pad's node: as template and emit in one, with the registers numbered as they are met
  def copy_pad(g, i, codes, known, fresh, out)
    t = FlatBuf.new
    @regs = @info.pad_regs
    template(g, i, codes, @info.labels, t)
    @info.pad_regs = @regs
    ends = []     # the open forms, as in emit_forms: an argument may be a form
    n = t.op.length
    j = 0
    while j < n
      while ends.length > 0 && ends[ends.length - 2] == j
        out.close(ends.pop)
        ends.pop
      end
      a = t.op[j]
      if t.span[j] != 0
        ends << j + t.span[j] << out.open(a)
      elsif a.is_a?(Integer) && a < 0
        v = -a - 1
        k = v & 3
        x = v >> 2
        if k == 1 && @arg_at[x] >= 0
          out.copy(@from.op, @from.span, @arg_at[x])
        elsif k == 0
          if x < known
            a = -(@base + x) - 1
          else
            fresh[x] = (@next += 1) - 1 if fresh[x].nil?
            a = -fresh[x] - 1
          end
          out.atom(a)
        else
          out.atom(k == 1 ? @args[x] : (k == 2 ? @slots[x] : label(x)))
        end
      else
        out.atom(a)
      end
      j += 1
    end
    while ends.length > 0
      out.close(ends.pop)
      ends.pop
    end
  end

  # The callee's states, pad numbers and type ids in the caller's numbering (eh_renumber), in place: no form changes its length.
  def renumber(op, span, i, stop, zero)
    while i < stop
      if span[i] != 0
        case op[i]
        when :"eh-state"
          if op[i + 1] == @a0
            op[i] = zero[0]
            op[i + 1] = zero[1]
          else
            q = @pad_ids[op[i + 1]]
            raise FlatError, "eh-state #{@ir.atom_text(op[i + 1])}: no such pad" if q.nil?

            op[i + 1] = q
          end
          i += 1
        when :"eh-tid"
          op[i + 1] = @tids[op[i + 1]] || op[i + 1]
          i += 1
        when :"eh-inline-begin", :"eh-inline-end", :"eh-state-outer", :"eh-resume-outer", :"eh-outer"
          a = op[i + 1]
          op[i + 1] = @suffix[a] ||= @ir.atom(@ir.atom_text(a) + "_" + @ir.atom_text(zero[1]))
          i += 1
        end
      end
      i += 1
    end
  end

  # A pad's node with its (eh-resume EXC) forms replaced by (eh-resume-outer K EXC SEL) (eh_resumes)
  def resumes(q, i, sel, out)
    if q.span[i] == 0
      out.atom(q.op[i])
      return
    end
    if q.op[i] != :"eh-resume"
      at = out.open(q.op[i])
      j = i + 1
      stop = i + q.span[i]
      while j < stop
        resumes(q, j, sel, out)
        j += q.span[j] == 0 ? 1 : q.span[j]
      end
      out.close(at)
      return
    end
    reg = nil
    if sel
      reg = -@next - 1
      @next += 1
      at = out.open(:let)
      out.atom(reg)
      out.atom(:long)
      ld = out.open(:load)
      out.atom(:long)
      out.atom(sel)
      out.close(ld)
      out.close(at)
    end
    at = out.open(:"eh-resume-outer")
    out.atom(number(@k))
    out.copy(q.op, q.span, i + 1)
    out.atom(reg) if reg
    out.close(at)
  end

  # ---- a visit of a caller ----

  # The function f with its calls expanded, or nil when none is.
  def visit(f, over, over_plain, cap)
    op = f.op
    span = f.span
    sites = f.sites
    @from = f
    @over = over
    @over_plain = over_plain
    @cap = cap
    @out = nil
    @next = f.top + 1
    @caller_size = f.cost
    @section = head_facts(f).section
    @eh_changed = false
    @need_slots = false
    edits = []        # of each expanded call: the statement's index, and by how much its place grew
    refs = []         # what the copies name
    new_sites = []
    @count = 0
    @cost = 0
    gone = 0          # the count and cost of the calls that went, and what they named
    gone_cost = 0
    lost = []
    from = 0
    s = 0
    kept = 0          # the sites before this one that stay, from here
    while s < sites.length
      g = @fns[sites[s + 2]]
      unless wanted?(g)
        s += 3
        next
      end
      if @out.nil?
        @out = @out_buf.reset
        @hoist = @hoist_buf.reset
        eh_state(f)
      end
      at = sites[s]
      mark = @out.op.length
      # what is before the statement, when it is expanded, goes first: the copy is written after it
      if expandable_after(f, from, at, mark, sites[s + 1], g)
        start = @out.op.length - @copied
        shift = start - at
        while kept < s
          new_sites << sites[kept] + shift << sites[kept + 1] + shift << sites[kept + 2]
          kept += 3
        end
        kept = s + 3
        n = span[at]
        edits << at << @copied - n
        c = @count
        k = @cost
        scan(op, span, at, at + n, lost, [])
        gone += 2 * (@count - c)
        gone_cost += 2 * (@cost - k)
        scan(@out.op, @out.span, start, @out.op.length, refs, new_sites)
        from = at + n
      end
      s += 3
    end
    return nil if edits.empty?

    shift = @out.op.length - from
    @out.op.concat(op[from, op.length - from])
    @out.span.concat(span[from, span.length - from])
    while kept < sites.length
      new_sites << sites[kept] + shift << sites[kept + 1] + shift << sites[kept + 2]
      kept += 3
    end
    @edits = edits
    @edit = 0
    @shift = 0
    respan(span, 0)
    finish(f, refs, lost, new_sites, @count - gone, @cost - gone_cost)
  end

  # Writes f's nodes from `from` to `at`, then the copy; takes the first back when the call stays. @copied: the copy's length
  def expandable_after(f, from, at, mark, c, g)
    n = @hoist.op.length
    @out_real = @out
    @out = @copy_buf.reset
    ok = expand(at, c, g)
    copy = @out
    @out = @out_real
    return false unless ok

    raise FlatError, "slots of a call that stays" if n > @hoist.op.length || mark != @out.op.length

    @out.op.concat(f.op[from, at - from])
    @out.span.concat(f.span[from, at - from])
    @out.concat(copy)
    @copied = copy.op.length
    true
  end

  # The spans of the forms around the edits. The form at i of the old arrays holds the next edit.
  def respan(span, i)
    at = i + @shift
    before = @shift
    edits = @edits
    j = i + 1
    stop = i + span[i]
    while j < stop && @edit < edits.length && edits[@edit] < stop
      n = span[j] == 0 ? 1 : span[j]
      if edits[@edit] == j
        @shift += edits[@edit + 1]
        @edit += 2
      elsif edits[@edit] < j + n
        respan(span, j)
      end
      j += n
    end
    @out.span[at] = span[i] + @shift - before
  end

  # The caller's exception tables, before its first copy
  def eh_state(f)
    @types = []
    @pads = []
    @next_pad = 0
    first = true
    f.children(0, 1).each do |c|
      if f.form?(c, :"eh-types") && first
        first = false
        f.children(c).each do |t|
          n = f.span[t] == 0 ? 1 : f.span[t]
          @types << FlatForm.new(f.op[t, n], f.span[t, n])
        end
      elsif f.form?(c, :"eh-pad")
        k = @ir.atom_text(f.op[c + 1]).to_i
        @next_pad = k if k > @next_pad
      end
    end
  end

  # The rewritten function: the hoisted slots after its header, and its exception tables (insert_slots, eh_write_back)
  def finish(f, refs, lost, sites, count, cost)
    hoist = @hoist
    out = hoist.op.length == 0 && !@eh_changed ? @out.form : FlatForm.new(@out.op, @out.span)
    out.sym = f.sym
    out = write_back(out) if @eh_changed
    if hoist.op.length > 0
      at = 2
      out.children(0, 1).each { |c| at = c + out.span[c] if out.span[c] > 0 && FLAT_HEADER[out.op[c]] }
      n = hoist.op.length
      # (arrays of their own from the start: no buffer to copy out of afterwards)
      op = out.op[0, at].concat(hoist.op).concat(out.op[at, out.op.length - at])
      span = out.span[0, at].concat(hoist.span).concat(out.span[at, out.span.length - at])
      span[0] = op.length
      out = FlatForm.new(op, span)
      out.sym = f.sym
      i = 0
      while i < sites.length
        if sites[i] >= at
          sites[i] += n
          sites[i + 1] += n
        end
        i += 3
      end
    end
    out.head_facts = f.head_facts
    out.top = @next - 1
    refs_of = @ref_count
    if @eh_changed
      scan_form(f) if f.refs.nil?
      scan_form(out)
      f.refs.each { |r| refs_of[r] -= 1 }
      out.refs.each { |r| refs_of[r] = (refs_of[r] || 0) + 1 }
      return out
    end
    @count = 0
    @cost = 0
    scan(hoist.op, hoist.span, 0, hoist.op.length, refs, [])
    out.count = f.count + count + @count
    out.cost = f.cost + cost + @cost
    out.sites = sites
    lost.each { |r| refs_of[r] -= 1 }
    refs.each { |r| refs_of[r] = (refs_of[r] || 0) + 1 }
    # (they are asked for again only when the function's exception tables are rewritten: scan_form finds them then)
    out.refs = nil
    out
  end

  def write_back(f)
    kids = f.children(0, 1)
    if @need_slots
      exc = false
      sel = false
      names = kids.select { |c| f.form?(c, :slot) }.map { |c| f.op[c + 1] }
      h = FlatForm.new(@hoist.op, @hoist.span)
      i = 0
      while i < h.op.length
        names << h.op[i + 1]
        i += h.span[i]
      end
      a = @ir.atom("\"eh.exc\"")
      b = @ir.atom("\"eh.sel\"")
      names.each do |x|
        exc = true if x == a
        sel = true if x == b
      end
      unless exc
        at = @hoist.open(:slot)
        @hoist.atom(a)
        @hoist.pair(:ptr, :void)
        @hoist.atom(@a8)
        @hoist.atom(@a8)
        @hoist.close(at)
      end
      hoist_scalar(b + 1, :long, @a8) unless sel
    end
    out = @last_buf.reset
    out.open(:function)
    out.atom(f.op[1])
    placed = false
    kids.each do |c|
      next if f.form?(c, :"eh-types")

      if !placed && !(f.span[c] > 0 && FLAT_HEADER[f.op[c]])
        write_types(out)
        placed = true
      end
      out.copy(f.op, f.span, c)
    end
    write_types(out) unless placed
    @pads.each { |p| out.concat(p) }
    out.close(0)
    r = out.form
    r.sym = f.sym
    r
  end

  def write_types(out)
    return if @types.empty?

    at = out.open(:"eh-types")
    @types.each { |t| out.copy(t.op, t.span, 0) }
    out.close(at)
  end

  # ---- the pass ----

  def run(forms, report)
    fns = @fns
    forms.each do |f|
      next unless f.form?(0, :function)

      f.sym = @ir.syms[f.op[1]]
      fns[f.sym] = f
    end
    # each function's walk is its own work: by lanes when there are any, and then all that a walk can find at once
    walks = nil
    by_lane = FlatLanes.run_by(forms.map { |f| f.op.length }, @jobs) { |from, to| walk_range(forms, from, to) }
    if by_lane
      walks = []
      by_lane.each { |part| walks.concat(part) }
    end
    find_cycles(forms, walks)
    counts = @ref_count = Array.new(@ir.texts.length, 0)
    total = 1
    forms.each_with_index do |f, k|
      refs = nil
      if walks
        w = walks[k]
        refs = w[0]
        f.sites = w[1]
        f.count = w[2]
        f.cost = w[3]
        f.walked = w[6]
      else
        scan_form(f)
        refs = f.refs
      end
      total += f.count
      refs.each { |r| counts[r] += 1 }
      f.refs = nil
      next unless f.form?(0, :function)

      f.top = walks ? walks[k][4] : top_register(f)
    end
    units = @units
    if units      # the copies of other units' functions are not this one's size
      forms.each { |f| total -= f.count if f.sym && units[f.sym] == -1 }
    end
    budget = @max_growth > 0 ? total * @max_growth : nil
    plain_budget = @max_plain_growth > 0 ? total * @max_plain_growth : nil
    sizes = nil   # --unit-budgets: each unit's functions, now and as they may become
    limits = []
    if units && @budgets && budget
      sizes = []
      forms.each do |f|
        next unless f.sym

        u = units[f.sym] || 0
        sizes[u] = (sizes[u] || 0) + f.count if u >= 0
        # a function that several units have is a part of each one's size
        (@shares[f.sym] || []).each { |v| sizes[v] = (sizes[v] || 0) + f.count }
      end
      sizes.each { |n| limits << (n || 0) * @max_growth }
    end
    inlined = 0
    caps = @tiers.select { |c| c > 0 && (@max_callee <= 0 || c < @max_callee) } + [nil]
    # with units, the calls inside a unit first, then those that cross units (pathb-ir-opt.rb inline_pass says why)
    steps = []
    steps.concat(caps.map { |c| [true, c] }) if units
    steps.concat(caps.map { |c| [false, c] })
    steps.each do |step|
      @local_only = step[0]
      cap = step[1]
      @max_depth.times do
        round = @k
        done = 0
        once = @once = []
        forms.each { |f| once[f.sym] = true if f.sym && counts[f.sym] == 1 && head_facts(f).once_ok }
        i = 0
        while i < forms.length
          f = forms[i]
          unit = units && f.sym ? units[f.sym] || 0 : 0
          if f.sym && f.sites.length > 0 && unit >= 0
            @unit = unit
            over = !budget.nil? && total > budget
            over = sizes[unit] > limits[unit] if sizes
            unless over && @tiny <= 0
              g = visit(f, over, !plain_budget.nil? && total > plain_budget, cap)
              if g
                done += 1
                total += g.count - f.count
                sizes[unit] += g.count - f.count if sizes
                forms[i] = g
                fns[g.sym] = g
              end
            end
          end
          i += 1
        end
        inlined += @k - round
        break if done == 0
      end
    end
    # the templates and the lists of calls have served
    forms.each { |f| f.info = f.sites = f.walked = nil }
    @fns = []
    @cycles = []
    $stderr.write("pathb-ir-flat: made #{inlined} copies\n") if report
    forms
  end
end

# A function written again with some of its forms replaced: at has their indexes, ascending, and change(k), which the subclass
# has, writes what goes in the place of the k-th to @buf. It returns whether the form goes (no other index is in it then); when it does
# not, the form follows what was written.
class FlatRewrite < FlatPass
  def rewrite(f, at)
    @buf ||= FlatBuf.new
    @buf.reset
    @f = f
    @at = at
    @e = 0
    emit(0)
    @buf.form
  end

  def emit(i)
    op = @f.op
    span = @f.span
    at = @at
    if @e < at.length && at[@e] == i
      @e += 1
      return if change(@e - 1)
    end
    n = span[i]
    stop = i + n
    if n == 0 || @e >= at.length || at[@e] >= stop
      @buf.copy(op, span, i)
      return
    end
    b = @buf.open(op[i])
    j = i + 1
    while j < stop
      emit(j)
      j += span[j] == 0 ? 1 : span[j]
    end
    @buf.close(b)
  end
end

# --strip-leaf-eh and --shrink-eh-frames (strip_leaf_eh_pass, drop_unused_guards_pass and shrink_eh_frames_pass of
# pathb-ir-opt.rb, whose comments give the rules)
class FlatEh < FlatRewrite
  CONTAINERS = { block: true, then: true, else: true, body: true, step: true, loop: true, if: true, switch: true }.freeze

  def initialize(ir)
    super(ir)
    @top = ir.atom("@\"__curr_eh_stack_entry\"")
    @region = ir.atom("@\"__eh_curr_region\"")
  end

  def change(_k)
    true
  end

  def strip(forms, report)
    total = 0
    framed = forms.map { |f| f.form?(0, :function) ? eh_frames(f) : nil }
    if framed.any? { |x| x && !x.empty? }
      defs = functions(forms)
      bad = throwing(forms, defs)
      i = 0
      while i < forms.length
        if framed[i] && !framed[i].empty? && !throws?(forms[i], defs, bad)
          at = dead(forms[i], framed[i])
          if at && !at.empty?
            total += at.length
            forms[i] = rewrite(forms[i], at)
          end
        end
        i += 1
      end
    end
    $stderr.write("pathb-ir-flat: dropped #{total} EH frame statement(s) of functions that cannot throw\n") if report
    forms
  end

  # throwing_calls(f, bad) > 0
  def throws?(f, defs, bad)
    op = f.op
    span = f.span
    i = 2
    n = op.length
    while i < n
      if op[i] == :call && span[i] > 0
        c = f.child(i, 1)
        return true unless kind?(f, c, FlatIR::FUNC)

        g = @ir.syms[op[c]]
        return true unless nothrow?(g) || (defs[g] && !bad[g])
      end
      i += 1
    end
    false
  end

  # The atom at i, or nil for a form or no node
  def atom_at(f, i)
    i >= 0 && f.span[i] == 0 ? f.op[i] : nil
  end

  # The indexes of the statements that set up and read the frames (leaf_eh_function), or nil when what is left names one of the
  # frames or of the registers that go
  def dead(f, frames)
    op = f.op
    span = f.span
    gone = {}     # the frames' atoms $"x" and the registers that went
    frames.each { |c| gone[@ir.local_of(op[c + 1])] = true }
    at = []
    i = 2
    n = op.length
    while i < n
      if span[i] == 0
        i += 1
        next
      end
      h = op[i]
      drop = false
      if h == :slot
        a = atom_at(f, f.child(i, 0))
        drop = kind?(f, i + 1, FlatIR::STRING) && !gone[@ir.local_of(a)].nil?
      elsif h == :"life-start" || h == :"life-end"
        a = atom_at(f, f.child(i, 0))
        drop = a.is_a?(Integer) && a >= 0 && !gone[a].nil?
      elsif h == :store
        a = atom_at(f, f.child(i, 1))
        drop = a == @top || a == @region || !gone[a].nil?
      elsif h == :let
        v = f.child(i, 2)
        if v >= 0 && span[v] > 0
          vh = op[v]
          a = nil
          if vh == :offset || vh == :index
            a = atom_at(f, f.child(v, 0))
          elsif vh == :bitcast || vh == :load
            a = atom_at(f, f.child(v, 1))
          end
          if a && (!gone[a].nil? || (vh == :load && (a == @top || a == @region)))
            drop = true
            gone[op[i + 1]] = true
          end
        end
      end
      if drop
        at << i
        i += span[i]
      else
        i += 1
      end
    end
    # what is left
    k = 0
    i = 2
    while i < n
      if k < at.length && at[k] == i
        k += 1
        i += span[i]
      else
        return nil if span[i] == 0 && op[i].is_a?(Integer) && !gone[op[i]].nil?

        i += 1
      end
    end
    at
  end

  # The (eh-noexcept) of the functions where nothing throws goes.
  def drop_guards(forms, report)
    n = 0
    i = 0
    while i < forms.length
      f = forms[i]
      if f.form?(0, :function)
        at = f.children(0, 1).select { |c| f.form?(c, :"eh-noexcept") }
        if !at.empty? && quiet_leaf?(f)
          forms[i] = rewrite(f, at)
          n += 1
        end
      end
      i += 1
    end
    $stderr.write("pathb-ir-flat: dropped #{n} unused noexcept guard(s)\n") if report
    forms
  end

  def shrink(forms, report)
    saved = 0
    forms.each do |f|
      next unless f.form?(0, :function)

      eh_frames(f).each do |c|
        next if f.child(c, 3) < 0

        e = extent(f, @ir.local_of(f.op[c + 1]))
        next if e.nil?

        k = f.child(c, 2)
        old = @ir.atom_text(f.op[k]).to_i
        size = (e + 7) / 8 * 8
        next unless size < old

        saved += old - size
        f.op[k] = @ir.atom(size.to_s)
      end
    end
    $stderr.write("pathb-ir-flat: cut #{saved} byte(s) off the EH frames\n") if report
    forms
  end

  def mentions?(f, i, atom, regs)
    op = f.op
    span = f.span
    stop = i + (span[i] == 0 ? 1 : span[i])
    while i < stop
      a = op[i]
      return true if a.is_a?(Integer) && (a == atom || !regs[a].nil?) && span[i] == 0

      i += 1
    end
    false
  end

  # The byte extent of the accesses to the frame $"x" with the atom `atom`, or nil when it is used in another way (eh_frame_extent)
  def extent(f, atom)
    op = f.op
    span = f.span
    regs = { atom => 0 }   # an address in the frame -> its offset
    most = 16
    i = 2
    top = 2                # the next child of the function itself
    n = op.length
    while i < n
      own = i == top
      top += span[i] == 0 ? 1 : span[i] if own
      if span[i] == 0
        i += 1
        next
      end
      h = op[i]
      if CONTAINERS[h]
        i += 1
        next
      end
      after = i + span[i]
      if own && h == :slot
        i = after
        next
      end
      known = false
      if h == :let && f.child(i, 2) >= 0 && f.child(i, 3) < 0
        v = f.child(i, 2)
        if span[v] > 0
          vh = op[v]
          two = f.child(v, 1) >= 0 && f.child(v, 2) < 0
          if two && (vh == :offset || vh == :bitcast)
            a = atom_at(f, f.child(v, vh == :offset ? 0 : 1))
            base = a.is_a?(Integer) ? regs[a] : nil
            if base
              known = true
              if vh == :offset
                k = f.child(v, 1)
                t = span[k] == 0 ? @ir.atom_text(op[k]) : ""
                return nil unless digits?(t)

                base += t.to_i
              end
              regs[op[i + 1]] = base
            end
          elsif two && vh == :load
            a = atom_at(f, f.child(v, 1))
            base = a.is_a?(Integer) ? regs[a] : nil
            if base
              known = true
              size = scalar_size(f, v + 1)
              return nil if size.nil?

              e = base + size.to_i
              most = e if e > most
            end
          end
        end
      elsif (h == :"life-start" || h == :"life-end") && atom_at(f, f.child(i, 0)) == atom
        known = true
      elsif h == :store && f.child(i, 2) >= 0 && f.child(i, 3) < 0
        a = atom_at(f, f.child(i, 1))
        v = f.child(i, 2)
        if a == @top && atom_at(f, v) == atom
          known = true
        elsif a.is_a?(Integer) && regs[a]
          known = true
          size = scalar_size(f, i + 1)
          return nil if size.nil? || mentions?(f, v, atom, regs)

          e = regs[a] + size.to_i
          most = e if e > most
        end
      end
      return nil if !known && mentions?(f, i, atom, regs)

      i = after
    end
    most
  end

  def digits?(s)
    return false if s.empty?

    i = 0
    n = s.bytesize
    while i < n
      b = s.getbyte(i)
      return false if b < 48 || b > 57

      i += 1
    end
    true
  end
end

# What --hoist-pure knows of a function (hp_state): the roots of its registers (by number) and of what its slots hold, whether a
# register's type is a pointer (nil: it has none), and the registers that a (set) writes
class FlatRoots
  attr_reader :regs, :pointer, :slots, :sets

  def initialize
    @regs = []
    @pointer = []
    @slots = {}
    @sets = {}
  end
end

# A function's writes and reads outside its frame (hp_summaries)
class FlatEffect
  attr_reader :w, :r, :opaque

  def initialize(w, r, opaque)
    @w = w
    @r = r
    @opaque = opaque
  end
end

# A loop (hp_loop_info): what it writes, the registers it defines, and the flags of its memoised calls
class FlatLoop
  attr_reader :at, :flags
  attr_accessor :w, :defs, :opaque

  def initialize(at)
    @at = at
    @flags = []
  end
end

# --hoist-pure (hoist_pure_pass of pathb-ir-opt.rb): a pure call in a loop, with arguments that the loop does not change, is computed
# once per entry to the loop. The comments there say when that is right. A root of a pointer ("P0", "L:x", "G:x" and "U" there) is an
# Integer here, 4 * i + kind: kind 0 unknown memory, 1 the i-th parameter's pointee, 2 a global and 3 a slot, i being the atom.
# The analysis reads a register that has no roots yet as unknown memory, and a slot keeps what was once put in it, so the result
# depends on the order of the visits: it is the order of that file.
class FlatHoist < FlatRewrite
  UNKNOWN = [0].freeze
  NONE = [].freeze
  OPAQUE = { "asm-block": true, "asm-decl": true, fence: true, "load.v": true, "store.v": true, label: true }.freeze
  LET = 0
  SET = 1
  CALL = 2
  RETURN = 3
  STORE = 4

  attr_accessor :jobs

  def initialize(ir)
    super(ir)
    @jobs = 1       # the lanes the tables and the searches are made by (FlatLanes)
    @single = {}    # a root -> the Array of it alone
    @a0 = ir.atom("0")
    @a1 = ir.atom("1")
    @a8 = ir.atom("8")
  end

  def single(root)
    @single[root] ||= [root].freeze
  end

  # hp_ptr? of the type at i
  def pointer?(f, i)
    return false if i < 0

    op = f.op
    span = f.span
    while span[i] > 1 && (op[i] == :const || op[i] == :volatile) && (span[i + 1] == 0 ? 1 : span[i + 1]) == span[i] - 1
      i += 1
    end
    span[i] > 0 && op[i] == :ptr
  end

  # The size of the type at i when it is one of HP_SIZES, as text
  def plain_size(f, i)
    return nil if i < 0 || f.span[i] != 0 || f.op[i] == :signed_char

    f.op[i].is_a?(Symbol) ? FLAT_SIZES[f.op[i]] : nil
  end

  def reg_roots(st, a)
    st.regs[-a - 1] || UNKNOWN
  end

  # hp_base_roots of the node at i
  def base_roots(f, i, st)
    return NONE if i < 0

    a = f.op[i]
    if f.span[i] == 0
      return NONE if a.is_a?(Symbol)
      return roots(f, i, st) if a >= 0

      return st.pointer[-a - 1] == false ? UNKNOWN : reg_roots(st, a)
    end
    case a
    when :const, :null then NONE
    when :load, :offset, :index, :bitcast then roots(f, i, st)
    else UNKNOWN
    end
  end

  # hp_roots of the node at i
  def roots(f, i, st)
    return NONE if i < 0

    a = f.op[i]
    if f.span[i] == 0
      return NONE if a.is_a?(Symbol)
      return st.sets[a] ? UNKNOWN : reg_roots(st, a) if a < 0

      k = @ir.kinds[a]
      return single(a * 4 + 3) if k == FlatIR::LOCAL
      return single(a * 4 + 2) if k == FlatIR::GLOBAL || k == FlatIR::EH_TOP

      return NONE
    end
    case a
    when :const, :null then NONE
    when :load
      return NONE unless pointer?(f, f.child(i, 0))

      c = f.child(i, 1)
      local?(f, c) ? (st.slots[f.op[c]] || NONE) : UNKNOWN
    when :offset, :index then base_roots(f, f.child(i, 0), st)
    when :bitcast then pointer?(f, f.child(i, 0)) ? base_roots(f, f.child(i, 1), st) : NONE
    else pointer?(f, f.child(i, 0)) ? UNKNOWN : NONE
    end
  end

  def add_slot(st, slot, add)
    old = st.slots[slot] || NONE
    all = old
    add.each { |r| all = all + [r] unless all.include?(r) }
    return false if all.length == old.length

    st.slots[slot] = all
    true
  end

  # The slots whose address is in list hold unknown memory from now on. Whether that is new
  def escape(list, st)
    changed = false
    list.each { |r| changed = true if r & 3 == 3 && add_slot(st, r >> 2, UNKNOWN) }
    changed
  end

  # hp_state
  def state(f)
    st = FlatRoots.new
    op = f.op
    span = f.span
    f.children(0, 1).each do |c|
      next unless f.form?(c, :params)

      f.children(c).each_with_index do |p, i|
        a = op[p + 1]
        next unless span[p] > 1 && a.is_a?(Integer) && a < 0

        st.regs[-a - 1] = single(i * 4 + 1)
        t = f.child(p, 2)
        st.pointer[-a - 1] = t < 0 ? nil : pointer?(f, t)
      end
    end
    # the statements, two entries each: the kind and the index
    lets = []
    effects = []
    steps = []
    i = 0
    n = op.length
    while i < n
      if span[i] > 0
        k = case op[i]
            when :let then LET
            when :set then SET
            when :call then CALL
            when :return then RETURN
            when :store then STORE
            end
        if k
          st.sets[op[i + 1]] = true if k == SET
          (k == LET ? lets : effects) << k << i
          steps << k << i
        end
      end
      i += 1
    end
    changed = step(f, st, lets)
    changed = true if step(f, st, effects)
    while changed
      changed = step(f, st, steps)
    end
    st
  end

  # One visit of the statements of list. Whether something changed
  def step(f, st, list)
    op = f.op
    span = f.span
    changed = false
    j = 0
    while j < list.length
      k = list[j]
      i = list[j + 1]
      j += 2
      if k == LET
        a = op[i + 1]
        next unless a.is_a?(Integer) && a < 0

        t = f.child(i, 1)
        x = -a - 1
        st.pointer[x] = pointer?(f, t)
        r = st.sets[a] ? UNKNOWN : roots(f, t < 0 ? -1 : f.child(i, 2), st)
        old = st.regs[x]
        unless old.equal?(r) || old == r
          st.regs[x] = r
          changed = true
        end
      elsif k == CALL
        c = f.child(i, 2)
        stop = i + span[i]
        while c >= 0 && c < stop
          changed = true if escape(roots(f, c, st), st)
          c += span[c] == 0 ? 1 : span[c]
        end
      elsif k == RETURN
        changed = true if span[i] > 1 && escape(roots(f, i + 1, st), st)
      elsif k == SET
        changed = true if escape(roots(f, f.child(i, 1), st), st)
      else
        r = roots(f, f.child(i, 2), st)
        changed = true if escape(r, st)
        a = f.child(i, 1)
        if local?(f, a)
          add = if pointer?(f, i + 1) then r
                elsif plain_size(f, i + 1) then NONE
                else UNKNOWN
                end
          changed = true if add_slot(st, op[a], add)
        else
          changed = true if escape(roots(f, a, st), st)
        end
      end
    end
    changed
  end

  # The state of the function with the number g, made when it is first asked for
  def state_of(g)
    @states[g] ||= state(@defs[g])
  end

  # What find finds in the function f: the calls to memoise and the loops that have them, by index; nil when there is none.
  def search(f)
    @found = {}
    @count = 0
    find(f, 0, nil, @states[@ir.syms[f.op[1]]] || state_of(@ir.syms[f.op[1]]))
    @count > 0 ? @found : nil
  end

  # The function's stores, loads and calls (hp_items), two entries each: 0 and the index of a store's address, 1 and that of a load's, 2
  # and a call's index; nil when it is opaque by itself.
  def items(f)
    op = f.op
    span = f.span
    out = []
    i = 0
    n = op.length
    while i < n
      if span[i] > 0
        h = op[i]
        if h == :store
          out << 0 << f.child(i, 1)
        elsif h == :load
          out << 1 << f.child(i, 1)
        elsif h == :call
          return nil if callee(f, i) < 0

          out << 2 << i
        elsif OPAQUE[h]
          return nil
        end
      end
      i += 1
    end
    out
  end

  # The number of the module's function that the call at i calls, or -1
  def callee(f, i)
    c = f.child(i, 1)
    return -1 unless kind?(f, c, FlatIR::FUNC)

    g = @ir.syms[f.op[c]]
    @defs[g] ? g : -1
  end

  # The roots q of a callee as the call at i has them (hp_map), added to the Hash out
  def map_roots(q, f, i, st, out)
    q.each do |r|
      if r & 3 == 1
        c = f.child(i, 2 + (r >> 2))
        if c >= 0
          base_roots(f, c, st).each { |x| out[x] = true }
        else
          out[0] = true
        end
      else
        out[r] = true
      end
    end
  end

  # The effects of the module's functions (hp_summaries)
  # The function g by itself, before the summaries: its state, its items with the roots in place of an address, and the functions
  # it calls; nil when it is opaque by itself. Nothing of another function is read, so the functions' tables are made side by side.
  def table_of(g)
    f = @defs[g]
    list = items(f)
    return nil if list.nil?

    st = state(f)
    own = []
    to = []
    j = 0
    while j < list.length
      k = list[j]
      if k == 2
        own << 2 << list[j + 1]
        c = callee(f, list[j + 1])
        to << c unless to.include?(c)
      else
        own << k << roots(f, list[j + 1], st)
      end
      j += 2
    end
    [st, own, to]
  end

  # A pass of a lane's own: this one's tables to read, and memos of its own.
  def lane
    pass = FlatHoist.new(@ir)
    pass.share(@defs, @states, @summ, @pure)
    pass
  end

  def share(defs, states, summ, pure)
    @defs = defs
    @states = states
    @summ = summ
    @pure = pure
  end

  def summaries(order)
    summ = @summ
    open = []
    its = []
    calls = []
    tables = FlatLanes.run(order.length, @jobs) do |from, to|
      pass = lane
      (from...to).map { |k| pass.table_of(order[k]) }
    end
    tables = tables ? tables.flatten(1) : order.map { |g| table_of(g) }
    order.each_with_index do |g, k|
      t = tables[k]
      if t.nil?
        summ[g] = FlatEffect.new(NONE, NONE, true)
        next
      end
      @states[g] = t[0]
      its[g] = t[1]
      calls[g] = t[2]
      summ[g] = FlatEffect.new(NONE, NONE, false)
      open << g
    end
    tick = 0
    changed_at = []
    computed_at = []
    changed = true
    while changed
      changed = false
      open.each do |g|
        next if summ[g].opaque

        at = computed_at[g]
        next if at && calls[g].none? { |c| (changed_at[c] || 0) > at }

        s = summary(@defs[g], its[g], @states[g])
        computed_at[g] = tick
        next if same?(s, summ[g])

        summ[g] = s
        tick += 1
        changed_at[g] = tick
        changed = true
      end
    end
  end

  def summary(f, list, st)
    w = {}
    r = {}
    j = 0
    while j < list.length
      k = list[j]
      x = list[j + 1]
      j += 2
      if k == 0
        x.each { |q| w[q] = true }
      elsif k == 1
        x.each { |q| r[q] = true }
      else
        s = @summ[callee(f, x)]
        return FlatEffect.new(NONE, NONE, true) if s.opaque

        map_roots(s.w, f, x, st, w)
        map_roots(s.r, f, x, st, r)
      end
    end
    FlatEffect.new(outer(w), outer(r), false)
  end

  # The roots that are not slots
  def outer(h)
    out = []
    h.each { |q, _| out << q if q & 3 != 3 }
    out
  end

  def same?(a, b)
    a.opaque == b.opaque && a.w.length == b.w.length && a.r.length == b.r.length && a.w.all? { |q| b.w.include?(q) } &&
      a.r.all? { |q| b.r.include?(q) }
  end

  # hp_norm of the keys of h: a parameter's pointee is unknown memory to a loop
  def norm(h)
    out = {}
    h.each { |q, _| out[q & 3 == 1 ? 0 : q] = true }
    out
  end

  # hp_loop_info, for a loop that has a call to look at
  def loop_info(l, f, st)
    return unless l.w.nil?

    w = {}
    l.defs = {}
    l.opaque = false
    op = f.op
    span = f.span
    i = l.at
    stop = i + span[i]
    while i < stop
      if span[i] > 0
        h = op[i]
        if h == :let || h == :set
          l.defs[op[i + 1]] = true
        elsif h == :store
          roots(f, f.child(i, 1), st).each { |q| w[q] = true }
        elsif h == :call
          g = callee(f, i)
          if g < 0 || @summ[g].opaque
            l.opaque = true
          else
            map_roots(@summ[g].w, f, i, st, w)
          end
        elsif OPAQUE[h]
          l.opaque = true
        end
      end
      i += 1
    end
    l.w = norm(w)
  end

  # hp_memo_candidate? of the statement at i in the loop l
  def candidate?(f, i, l, st)
    return false unless f.form?(i, :let)

    c = f.child(i, 2)
    return false unless f.form?(c, :call)

    g = callee(f, c)
    return false unless g >= 0 && @pure[g]

    t = f.child(i, 1)
    return false unless plain_size(f, t) || pointer?(f, t)

    loop_info(l, f, st)
    return false if l.opaque

    span = f.span
    j = f.child(c, 2)
    stop = c + span[c]
    while j >= 0 && j < stop
      a = f.op[j]
      if span[j] == 0
        return false if a.is_a?(Integer) && a < 0 && l.defs[a]

        j += 1
      else
        return false unless a == :const || a == :null

        j += span[j]
      end
    end
    return true if l.w.empty?

    r = {}
    map_roots(@summ[g].r, f, c, st, r)
    r = norm(r)
    !(l.w[0] || r[0] || r.any? { |q, _| l.w[q] })
  end

  # The calls to memoise in the children of the form at i, in the loop l (nil: in none), as hp_rewrite meets them
  def find(f, i, l, st)
    span = f.span
    j = i + 1
    stop = i + span[i]
    while j < stop
      n = span[j]
      if n == 0
        j += 1
        next
      end
      if f.op[j] == :loop
        inner = FlatLoop.new(j)
        f.children(j).each { |c| find(f, c, inner, st) if span[c] > 0 }
        @found[j] = inner unless inner.flags.empty?
      elsif l && candidate?(f, j, l, st)
        @count += 1
        l.flags << @count
        @found[j] = @count
      else
        find(f, j, l, st)
      end
      j += n
    end
  end

  def flag_store(k, value)
    b = @buf
    s = b.open(:store)
    b.atom(:bool)
    b.atom(@ir.atom("$\"pc.d.#{k}\""))
    c = b.open(:const)
    b.atom(:bool)
    b.atom(value)
    b.close(c)
    b.close(s)
  end

  # Before a loop: its flags reset. In place of a call: hp_memo_stmts
  def change(k)
    i = @at[k]
    x = @found[i]
    b = @buf
    unless x.is_a?(Integer)
      x.flags.each { |d| flag_store(d, @a0) }
      return false
    end
    f = @f
    t = f.child(i, 1)
    flag = -(@next + 2 * (x - 1)) - 1
    value = @ir.atom("$\"pc.v.#{x}\"")
    block = b.open(:block)
    s = b.open(:let)
    b.atom(flag)
    b.atom(:bool)
    c = b.open(:load)
    b.atom(:bool)
    b.atom(@ir.atom("$\"pc.d.#{x}\""))
    b.close(c)
    b.close(s)
    test = b.open(:if)
    b.atom(flag)
    b.close(b.open(:then))
    other = b.open(:else)
    inner = b.open(:block)
    s = b.open(:let)
    b.atom(flag - 1)
    b.copy(f.op, f.span, t)
    b.copy(f.op, f.span, f.child(i, 2))
    b.close(s)
    s = b.open(:store)
    b.copy(f.op, f.span, t)
    b.atom(value)
    b.atom(flag - 1)
    b.close(s)
    flag_store(x, @a1)
    b.close(inner)
    b.close(other)
    b.close(test)
    b.close(block)
    s = b.open(:let)
    b.atom(f.op[i + 1])
    b.copy(f.op, f.span, t)
    c = b.open(:load)
    b.copy(f.op, f.span, t)
    b.atom(value)
    b.close(c)
    b.close(s)
    true
  end

  # The function g with the slots of its memoised calls (types: where each has its type in f) after its header (insert_slots)
  def with_slots(g, f, types)
    at = 2
    g.children(0, 1).each { |c| at = c + g.span[c] if g.span[c] > 0 && FLAT_HEADER[g.op[c]] }
    b = @buf.reset
    b.op.concat(g.op[0, at])
    b.span.concat(g.span[0, at])
    types.each_with_index do |t, k|
      s = b.open(:slot)
      b.atom(@ir.atom("\"pc.d.#{k + 1}\""))
      b.atom(:bool)
      b.atom(@a1)
      b.atom(@a1)
      b.close(s)
      size = plain_size(f, t)
      size = size ? @ir.atom(size) : @a8
      s = b.open(:slot)
      b.atom(@ir.atom("\"pc.v.#{k + 1}\""))
      b.copy(f.op, f.span, t)
      b.atom(size)
      b.atom(size)
      b.close(s)
    end
    n = g.op.length - at
    b.op.concat(g.op[at, n])
    b.span.concat(g.span[at, n])
    b.close(0)
    b.form
  end

  # Whether f has a loop and calls a pure function
  def work?(f)
    op = f.op
    span = f.span
    looped = false
    calls = false
    i = 2
    n = op.length
    while i < n
      if span[i] > 0
        if op[i] == :loop
          looped = true
        elsif op[i] == :call && !calls
          g = callee(f, i)
          calls = true if g >= 0 && @pure[g]
        end
        return true if looped && calls
      end
      i += 1
    end
    false
  end

  def run(forms, report)
    syms = @ir.syms
    @defs = functions(forms)
    @states = []
    @summ = []
    @pure = []
    order = []
    seen = []
    forms.each do |f|
      next unless f.form?(0, :function)

      g = syms[f.op[1]]
      order << g unless seen[g]
      seen[g] = true
    end
    summaries(order)
    any = false
    order.each do |g|
      s = @summ[g]
      any = @pure[g] = true if !s.opaque && s.w.empty?
    end
    if any
      bad = throwing(forms, @defs)
      any = false
      order.each do |g|
        next unless @pure[g]

        if bad[g] then @pure[g] = nil else any = true end
      end
    end
    total = 0
    # The search of a function reads the tables and changes only its own state: the functions are searched side by side, and
    # those with a call to memoise are rewritten here, in the module's order (the rewrite makes names).
    todo = []
    if any
      forms.each_with_index { |f, i| todo << i if f.form?(0, :function) && work?(f) }
    end
    hits = FlatLanes.run(todo.length, @jobs) do |from, to|
      pass = lane
      (from...to).map { |k| pass.search(forms[todo[k]]) }
    end
    hits = hits ? hits.flatten(1) : todo.map { |i| search(forms[i]) }
    todo.each_with_index do |i, k|
      next if hits[k].nil?

      f = forms[i]
      @found = hits[k]
      @count = @found.count { |_, v| v.is_a?(Integer) }
      total += @count
      low = -1    # the largest register is the smallest op
      f.op.each { |a| low = a if a.is_a?(Integer) && a < low }
      @next = -low
      at = @found.keys.sort
      types = at.select { |j| @found[j].is_a?(Integer) }.map { |j| f.child(j, 1) }
      forms[i] = with_slots(rewrite(f, at), f, types)
    end
    @defs = @states = @summ = nil
    $stderr.write("pathb-ir-flat: memoised #{total} pure call(s) in loops\n") if report
    forms
  end
end

FLAT_USAGE = "usage: pathb-ir-flat.rb [--prune-unused] [--strip-leaf-eh] [--inline] [--hoist-pure] [--shrink-eh-frames] [--merge-functions] " \
             "[--scope-facts] [--max-depth=N] [--max-callee=N] [--max-caller=N] [--big-caller=N] [--max-growth=F] [--max-plain-growth=F] [--max-tiny=N] [--tiers=A,B] " \
             "[--nothrow-extern=NAME,NAME] [--drop-imported=FILE] [--unit-budgets=FILE] [--report] [--parts=N [--min=BYTES] [--min-total=BYTES] [--jobs=N] --prefix=PATH] [FILE.ir | -]\n"

# --merge-functions: the calls of a copy of a function (an inline function or a template's instance, or a static function) that is
# the same as another but for the types its pointers point to go to that other one, as vector<A*>::push_back's to vector<B*>'s. The
# IR has every offset and size as a number, and what is loaded and stored as a type of its own, so a pointee's type is only a
# label. Only direct calls change: an address that is taken stays that function's own, so two functions still have two addresses.
# --prune-unused then drops the copies that nothing names. A line of the source, (loc FILE LINE), is not compared: with -g the code
# is the same as without it, and a merged function has the lines of the one that stays.
class FlatMerge < FlatPass
  HEADER = { ret: true, params: true, slot: true, static: true, weak: true, "always-inline": true, unchecked: true, system: true,
             "user-system": true }.freeze

  def initialize(ir)
    super(ir)
    @words = {}    # a word -> its number in a hash
    @plain = {}    # a word that makes a pointee's type more than a label
    %i[fn func volatile].each { |w| @plain[w] = false }
  end

  # Whether another function may stand in for f, or f for it: a copy that every object that needs it has, or a local function,
  # with nothing in its header that a linker or a start-up routine reads.
  def candidate?(f)
    local = false
    f.children(0, 2).each do |c|
      h = f.op[c]
      next if f.span[c] == 0 || !FLAT_HEADER[h]
      return false unless HEADER[h]

      if h == :weak
        return false if f.span[c] != 1    # (weak attr): another object may define another function

        local = true
      elsif h == :static
        local = true
      end
    end
    local
  end

  # Whether the pointer type at i names nothing but data (no function's signature, no volatile)
  def label?(f, i)
    op = f.op
    j = i + 1
    stop = i + f.span[i]
    while j < stop
      return false if @plain[op[j]] == false

      j += 1
    end
    true
  end

  # A number that f shares with the functions same? as it; the functions it calls go to calls.
  def key(f, calls)
    op = f.op
    span = f.span
    words = @words
    self_name = @ir.syms[op[1]]
    h = 7
    i = 2
    n = op.length
    while i < n
      a = op[i]
      if a.is_a?(Integer)
        if a >= 0 && @ir.kinds[a] == FlatIR::FUNC && @ir.syms[a] == self_name
          a = 1
        elsif a < 0
          a = 3 - a
        end
        h = (h * 31 + a) & 0xffffff
        i += 1
      elsif a == :ptr && span[i] > 0 && label?(f, i)
        h = (h * 31 + 2) & 0xffffff
        i += span[i]
      elsif a == :loc && span[i] > 0
        i += span[i]
      else
        if a == :call && span[i] > 0
          c = f.child(i, 1)
          calls << c if kind?(f, c, FlatIR::FUNC)
        end
        w = words[a]
        if w.nil?
          w = words.length + 1
          words[a] = w
        end
        h = (h * 31 + w) & 0xffffff
        i += 1
      end
    end
    h
  end

  # The first node at or after i of f, before stop, that is no (loc ...)
  def past_locs(f, i, stop)
    i += f.span[i] while i < stop && f.op[i] == :loc && f.span[i] > 0
    i
  end

  # Whether the nodes at i of f and j of g are the same but for the pointee types and the function's own name in a call of itself
  def same?(f, i, g, j)
    n = f.span[i]
    m = g.span[j]
    a = f.op[i]
    return m == 0 && a == g.op[j] if n == 0
    return false if m == 0 || a != g.op[j]
    return true if a == :ptr && label?(f, i) && label?(g, j)

    p = past_locs(f, i + 1, i + n)
    q = past_locs(g, j + 1, j + m)
    k = 0
    while p < i + n && q < j + m
      unless same?(f, p, g, q)
        return false unless k == 1 && a == :call && kind?(f, p, FlatIR::FUNC) && kind?(g, q, FlatIR::FUNC) &&
                            @ir.syms[f.op[p]] == @ir.syms[f.op[1]] && @ir.syms[g.op[q]] == @ir.syms[g.op[1]]
      end
      p = past_locs(f, p + (f.span[p] == 0 ? 1 : f.span[p]), i + n)
      q = past_locs(g, q + (g.span[q] == 0 ? 1 : g.span[q]), j + m)
      k += 1
    end
    p == i + n && q == j + m
  end

  def same_function?(f, g)
    a = f.children(0, 1).reject { |c| f.op[c] == :loc && f.span[c] > 0 }
    b = g.children(0, 1).reject { |c| g.op[c] == :loc && g.span[c] > 0 }
    return false if a.length != b.length

    a.each_with_index { |c, k| return false unless same?(f, c, g, b[k]) }
    true
  end

  # Whether a name is a string literal's of an inline function (_ZZ <function> E s, and _ <digits> after the first; a variable's
  # name has its length there). Its address says nothing, unlike a variable's, so equal ones can be one.
  def literal?(name)
    return false unless name.start_with?("_ZZ")

    n = name.bytesize
    n -= 1 while name.getbyte(n - 1) >= 48 && name.getbyte(n - 1) <= 57
    n -= 1 if n < name.bytesize && name.getbyte(n - 1) == 95    # _
    name.getbyte(n - 1) == 115 && name.getbyte(n - 2) == 69     # Es
  end

  # The text of a definition but for its name, and of the constant data it copies in place of the data's name
  def contents(f, datas)
    op = [f.op[0]] + f.op[2..-1]
    more = []
    op.each_with_index do |a, i|
      next unless a.is_a?(Integer) && a >= 0 && @ir.kinds[a] == FlatIR::GLOBAL

      d = datas[@ir.syms[a]]
      next if d.nil?

      op[i] = :data
      more << contents(d, [])
    end
    @ir.show(+"", FlatForm.new(op, [f.span[0] - 1] + f.span[2..-1])) + more.join
  end

  # The names of the literals that equal an earlier one become that one's in every form.
  def merge_literals(forms)
    datas = []    # the number of a name -> the constant data it names
    forms.each { |f| datas[@ir.syms[f.op[1]]] = f if f.form?(0, :data) }
    first = {}    # what a literal's definition is but for its name -> the number of that name
    to = []       # the number of a name -> the atom that takes its place
    any = false
    forms.each do |f|
      next unless f.form?(0, :global)

      s = @ir.syms[f.op[1]]
      next unless literal?(@ir.texts[s])

      text = contents(f, datas)
      t = first[text]
      if t.nil?
        first[text] = f.op[1]
      else
        to[s] = @ir.atom("@" + @ir.atom_text(t))
        any = true
      end
    end
    return unless any

    kinds = @ir.kinds
    syms = @ir.syms
    forms.each do |f|
      op = f.op
      i = 2
      n = op.length
      while i < n
        a = op[i]
        if a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::GLOBAL
          t = to[syms[a]]
          op[i] = t if t
        end
        i += 1
      end
    end
  end

  # The calls of a merged function in its callers can make those the same as others, so they are looked at again, until none is.
  def run(forms, report)
    merge_literals(forms)
    syms = @ir.syms
    defs = functions(forms)
    sites = []       # the number of a function's name -> its calls: a form, the index of the callee's atom, ...
    keys = []        # the number of a candidate's name -> its key
    buckets = {}     # a key -> the numbers of the functions that have it, each unlike the others
    gone = []
    work = []
    forms.each do |f|
      next unless f.form?(0, :function)

      s = syms[f.op[1]]
      next unless defs[s].equal?(f)

      calls = []
      h = key(f, calls)
      calls.each { |c| (sites[syms[f.op[c]]] ||= []) << f << c if defs[syms[f.op[c]]] }
      next unless candidate?(f)

      keys[s] = h
      work << s
    end
    merged = 0
    until work.empty?
      again = {}
      work.each do |s|
        f = defs[s]
        list = (buckets[keys[s]] ||= [])
        t = list.find { |x| same_function?(defs[x], f) }
        if t.nil?
          list << s
          next
        end
        gone[s] = true
        merged += 1
        calls = sites[s]
        next if calls.nil?

        atom = @ir.atom("&" + @ir.atom_text(defs[t].op[1]))
        kept = (sites[t] ||= [])
        k = 0
        while k < calls.length
          g = calls[k]
          g.op[calls[k + 1]] = atom
          kept << g << calls[k + 1]
          c = syms[g.op[1]]
          again[c] = true if c != s && keys[c]
          k += 2
        end
        sites[s] = nil
      end
      work = []
      again.each_key do |c|
        next if gone[c]

        list = buckets[keys[c]]
        list.delete(c) if list
        keys[c] = key(defs[c], [])
        work << c
      end
    end
    $stderr.write("pathb-ir-flat: merged #{merged} function(s) into others that are the same\n") if report
    forms
  end
end

# --parts=N --prefix=PATH: the module is written as parts that are compiled side by side, the files that
# scripts/pathb-lto-split.rb (whose comments say what a part is) makes of the module's text, without that text.
class FlatSplit
  # the least IR text of a part (pathb-lto-split.rb's MIN_PART)
  MIN_PART = 200_000

  attr_accessor :parts, :min, :least, :prefix, :jobs

  def initialize(ir)
    @ir = ir
    @parts = 0
    @min = MIN_PART
    @least = 0
    @prefix = nil
    @jobs = 1
  end

  # The bytes of the text of the nodes [i, stop) of f, each with the space or the parenthesis that follows it.
  def text_size(f, i, stop)
    op = f.op
    span = f.span
    names = @ir.names
    size = 0
    while i < stop
      a = op[i]
      if a.nil? then size -= 1    # (a form with no head has no space after its parenthesis)
      elsif a.is_a?(Symbol) then size += a.name.bytesize
      elsif a >= 0 then size += names[a].bytesize
      else
        k = -a - 1
        size += 2
        while k > 9
          k /= 10
          size += 1
        end
      end
      size += span[i] == 0 ? 1 : 3    # a space; "(", ")" and a space
      i += 1
    end
    size
  end

  # The bytes of the function f's line without the source locations of -g, which must not move the cuts. (A location that is the
  # last of its form keeps the space before it.)
  def function_size(f)
    op = f.op
    span = f.span
    n = op.length
    size = text_size(f, 0, n)    # (its last space is the line's end)
    ends = []    # the ends of the forms around i
    i = 0
    while i < n
      ends.pop while ends.length > 0 && ends[-1] <= i
      if span[i] == 3 && op[i] == :loc
        size -= text_size(f, i, i + 3)
        size += 1 if ends.length > 0 && ends[-1] == i + 3
      end
      ends << i + span[i] if span[i] != 0
      i += 1
    end
    size
  end

  # Whether the form f has a child (word) among those after its k-th.
  def marked?(f, word, k)
    f.children(0, k).any? { |i| f.form?(i, word) }
  end

  # Whether another part's use of the definition f needs its symbol made global.
  def internal?(f)
    case f.op[0]
    when :data then true
    when :global then marked?(f, :static, 1) && !marked?(f, :weak, 1)
    when :function
      after = false
      seen = 0
      f.children(0, 1).each do |i|
        if after
          return true if f.form?(i, :static)
          return false if f.span[i] == 0 || f.op[i] == :slot || f.op[i] == :weak
          seen += 1
          return false if seen == 16
        elsif f.form?(i, :params) then after = true
        end
      end
      false
    else false
    end
  end

  # An object or a string as a declaration of it, or nil.
  def declaration(f)
    op = f.op
    span = f.span
    words = f.op[0] == :data ? [:string] : [:static, :weak, :thread, :init, :unsupported]
    at = f.children(0, 1).find { |i| span[i] != 0 && words.include?(op[i]) && (op[i] != :unsupported || op[i + 1] == :init) }
    return nil if at.nil?

    # (a form's text up to a child: that of a form that ends there)
    cut = [at]
    cut.concat(span[1, at - 1])
    text = @ir.show(+"", FlatForm.new([:global].concat(op[1, at - 1]), cut))
    text = text.byteslice(0, text.bytesize - 1)
    return text << " 1 1 (extern))\n" if op[0] == :data

    text << (marked?(f, :thread, 1) ? " (thread) (extern))\n" : " (extern))\n")
  end

  # Writes the part p: the module's head and what every part has, the declarations of what it names of part 0, its forms; and the
  # list of its definitions that other parts name.
  # What the part with the forms in list names: [whether it names the name with the number s, at s; those numbers in the
  # order of their first use].
  def part_names(list)
    syms = @ir.syms
    kinds = @ir.kinds
    mark = []
    order = []
    list.each do |f|
      f.op.each do |a|
        next unless a.is_a?(Integer) && a >= 0

        kind = kinds[a]
        next unless kind == FlatIR::FUNC || kind == FlatIR::GLOBAL || kind == FlatIR::EH_TOP

        s = syms[a]
        next if mark[s]

        mark[s] = true
        order << s
      end
    end
    [mark, order]
  end

  # part_names of each part and the text of its forms, [mark, order, text] at the part's number, by lanes (FlatLanes' threads,
  # which read the module where it is: no process to start and no memory of it to copy), the part p by the lane p % lanes; nil
  # where there are no such threads.
  def part_lanes(out)
    n = out.length
    lanes = [@jobs, n, FlatLanes::MOST].min
    return nil if lanes < 2

    started = []
    begin
      # (a block of its own for each lane: w is that block's variable)
      lanes.times do |w|
        started << ThreadRactor.new do
          mine = []
          n.times do |p|
            next unless p % lanes == w

            text = +""
            words = {}
            regs = []
            out[p].each { |f| @ir.show_kept(text, f, words, regs) << "\n" }
            mine << part_names(out[p]) + [text]
          end
          mine
        end
      end
    rescue NameError, NotImplementedError
      return nil if started.empty?
    end
    results = started.map { |t| ThreadRactor.value_of(t) }
    return nil if results.length != lanes

    made = []
    n.times { |p| made << results[p % lanes][p / lanes] }
    made
  end

  def write_part(p, head, named, decls, list, globalize)
    text = head.dup
    named.each { |s| text << decls[s] if decls[s] } if p > 0
    text << "\n"
    File.open("#{@prefix}#{p}.ir", "wb") do |io|
      io.write(text)
      list.each { |f| io.write(@ir.show(+"", f) << "\n") }
    end
    File.write("#{@prefix}#{p}.globalize", globalize)
  end

  # Writes the parts of forms, and what the caller joins their objects with (PATH<K>.globalize, PATH.localize). Returns their number,
  # or 0 with nothing written: a small module, or a form that pathb-lto-split.rb does not know either.
  def run(forms)
    return 0 unless forms.length > 0 && forms[0].op[0] == :"ir-module"

    syms = @ir.syms
    kinds = @ir.kinds
    functions = []
    forms.each_with_index do |f, i|
      case f.op[0]
      when :function then functions << f
      when :global, :data, :declare, :"abi-type", :"x87-thunk", :alias, :contract then nil
      else return 0 if i > 0
      end
    end
    # each function's size is its own work: measured by lanes (FlatLanes), then laid out here
    sizes = FlatLanes.run_by(functions.map { |f| f.op.length }, @jobs) { |from, to| (from...to).map { |k| function_size(functions[k]) } }
    sizes = sizes ? sizes.flatten(1) : functions.map { |f| function_size(f) }
    total = 0
    sizes.each { |size| total += size }
    n = [@parts, total / [@min, 1].max, sizes.length].min
    return 0 if total < @least || n < 2

    # the functions, in order, to parts of about total / n bytes
    part_of = {}
    share = total.to_f / n
    k = 0
    filled = 0
    at = 0
    forms.each do |f|
      next unless f.op[0] == :function

      if filled >= share && k < n - 1
        k += 1
        filled = 0
      end
      s = syms[f.op[1]]
      part_of[s] = k if part_of[s].nil?
      filled += sizes[at]
      at += 1
    end
    out = []
    n.times { out << [] }
    common = []
    objects = {}    # the number of a name -> its definition (global or data), all in part 0
    forms.each_with_index do |f, i|
      next if i == 0

      case f.op[0]
      when :function then out[part_of[syms[f.op[1]]]] << f
      when :"abi-type", :declare then common << f
      when :global, :data
        if f.op[0] == :global && marked?(f, :extern, 1) then common << f
        else
          s = syms[f.op[1]]
          objects[s] = f if objects[s].nil?
          out[0] << f
        end
      when :"x87-thunk"
        quoted = f.op.select { |a| a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::STRING }
        if f.op[1] == :entry
          name = @ir.unquoted(quoted[0])
          out[part_of[syms[quoted[0]]] || part_of[@ir.number_of("__nfcxx_ldr_" + name)] || 0] << f
        else common << f
        end
      when :alias
        quoted = f.op.select { |a| a.is_a?(Integer) && a >= 0 && kinds[a] == FlatIR::STRING }
        out[(quoted.length > 1 ? part_of[syms[quoted[1]]] : nil) || 0] << f
      else out[0] << f
      end
    end
    # what each part names: the numbers of the names, in the order of their first use. With lanes, each part's is a lane's
    # work, and so is the text of its forms, which is most of this pass's time.
    made = part_lanes(out)
    marks = []
    named = []
    (made || out.map { |list| part_names(list) }).each do |facts|
      marks << facts[0]
      named << facts[1]
    end
    decls = {}
    named.each_with_index do |order, p|
      next if p == 0

      order.each do |s|
        f = objects[s]
        next if f.nil? || decls[s]

        decls[s] = declaration(f)
        return 0 if decls[s].nil?
      end
    end
    # which definitions other parts name (the lists are small: made here, in the parts' order)
    localize = +""
    local = {}
    globalized = []
    n.times do |p|
      globalize = +""
      out[p].each do |f|
        next unless internal?(f)

        s = syms[f.op[1]]
        next unless (0...n).any? { |q| q != p && marks[q][s] }

        name = @ir.texts[s]
        globalize << name << "\n"
        localize << name << "\n" unless local[s]
        local[s] = true
      end
      globalized << globalize
    end
    head = @ir.show(+"", forms[0]) << "\n"
    common.each { |f| @ir.show(head, f) << "\n" }
    # Without lanes, with --jobs=N, N processes write the parts side by side (each a copy of this one, so nothing is sent
    # between them). A process that cannot be made leaves its parts to this one.
    workers = [@jobs, n].min
    if made
      n.times do |p|
        text = head.dup
        named[p].each { |x| text << decls[x] if decls[x] } if p > 0
        text << "\n"
        File.open("#{@prefix}#{p}.ir", "wb") do |io|
          io.write(text)
          io.write(made[p][2])
        end
        File.write("#{@prefix}#{p}.globalize", globalized[p])
      end
      File.write("#{@prefix}.localize", localize)
      return n
    end
    pids = []
    mine = []
    n.times { |p| mine << p if workers < 2 || p % workers == 0 }
    (1...workers).each do |w|
      pid = begin
        fork do
          n.times { |p| write_part(p, head, named[p], decls, out[p], globalized[p]) if p % workers == w }
          $stdout.flush
          exit!(0)
        end
      rescue NotImplementedError, SystemCallError
        nil
      end
      if pid then pids << pid
      else n.times { |p| mine << p if p % workers == w }
      end
    end
    mine.each { |p| write_part(p, head, named[p], decls, out[p], globalized[p]) }
    failed = false
    pids.each do |pid|
      Process.wait(pid)
      failed = true unless $?.exitstatus == 0
    end
    raise FlatError, "a process that wrote a part of the module failed" if failed

    File.write("#{@prefix}.localize", localize)
    n
  end
end

# NFCXX_IR_FLAT_TIMES=1: the wall time of each step on stderr (docs/notes/pathb-ir-flat.md, "Lanes"). The output is unchanged.
class FlatTimes
  def initialize
    @on = !ENV["NFCXX_IR_FLAT_TIMES"].to_s.empty?
    @t0 = @last = now if @on
  end

  def now = Process.clock_gettime(Process::CLOCK_MONOTONIC)

  def lap(name)
    return unless @on

    t = now
    $stderr.write("pathb-ir-flat: time #{name.ljust(18)} #{((t - @last) * 1000).round} ms\n")
    @last = t
  end

  def total
    $stderr.write("pathb-ir-flat: time #{"total".ljust(18)} #{((now - @t0) * 1000).round} ms\n") if @on
  end
end

def flat_main(argv)
  file = nil
  prune = false
  inline = false
  strip = false
  hoist = false
  shrink = false
  merge = false
  report = false
  dropped = nil   # --drop-imported: the number of a name -> true
  ir = FlatIR.new
  pass = FlatInline.new(ir)
  split = FlatSplit.new(ir)
  times = FlatTimes.new
  argv.each do |a|
    if a == "--prune-unused" then prune = true
    elsif a == "--inline" then inline = true
    elsif a == "--strip-leaf-eh" then strip = true
    elsif a == "--hoist-pure" then hoist = true
    elsif a == "--shrink-eh-frames" then shrink = true
    elsif a == "--merge-functions" then merge = true
    elsif a.start_with?("--nothrow-extern=") then a[17..-1].split(",").each { |x| ir.nothrow[ir.number_of(x)] = true }
    elsif a == "--scope-facts" then pass.scope_facts = true
    elsif a.start_with?("--drop-imported=")
      dropped = []
      pass.units ||= []
      File.read(a[16..-1]).split("\n").each do |l|
        next if l.empty?

        k = ir.number_of(l)
        dropped[k] = true
        pass.units[k] = -1
      end
    elsif a.start_with?("--unit-budgets=")
      pass.units ||= []
      pass.budgets = true
      File.read(a[15..-1]).split("\n").each do |l|
        t = l.index("\t")
        next unless t

        k = ir.number_of(l[(t + 1)..-1])
        of = l[0, t].split(",").map { |x| x.to_i + 1 }
        if of.length > 1
          pass.units[k] = 0
          pass.shares[k] = of
        else
          pass.units[k] = of[0]
        end
      end
    elsif a == "--report" then report = true
    elsif a.start_with?("--parts=") then split.parts = a[8..-1].to_i
    elsif a.start_with?("--min=") then split.min = a[6..-1].to_i
    elsif a.start_with?("--min-total=") then split.least = a[12..-1].to_i
    elsif a.start_with?("--prefix=") then split.prefix = a[9..-1]
    elsif a.start_with?("--jobs=") then split.jobs = a[7..-1].to_i
    elsif a.start_with?("--lanes-min=")
      ir.lanes_min = a[12..-1].to_i
      FlatLanes.least = ir.lanes_min if ir.lanes_min > 0 && ir.lanes_min < FlatLanes::LEAST
    elsif a.start_with?("--max-depth=") then pass.max_depth = a[12..-1].to_i
    elsif a.start_with?("--max-callee=") then pass.max_callee = a[13..-1].to_i
    elsif a.start_with?("--max-caller=") then pass.max_caller = a[13..-1].to_i
    elsif a.start_with?("--big-caller=") then pass.big_caller = a[13..-1].to_i
    elsif a.start_with?("--max-growth=") then pass.max_growth = a[13..-1].to_f
    elsif a.start_with?("--max-plain-growth=") then pass.max_plain_growth = a[19..-1].to_f
    elsif a.start_with?("--max-tiny=") then pass.tiny = a[11..-1].to_i
    elsif a.start_with?("--tiers=") then pass.tiers = a[8..-1].split(",").map { |x| x.to_i }
    elsif a == "-" || !a.start_with?("--") then file = a
    else
      $stderr.write("pathb-ir-flat: no such option here: #{a}\n")
      return 3
    end
  end
  unless prune || inline || strip || hoist || shrink || merge || dropped
    $stderr.write(FLAT_USAGE)
    return 1
  end
  begin
    text = file.nil? || file == "-" ? $stdin.read : File.read(file)
    if inline && (text.include?("(eh-spec") || text.include?("work_group_static") || text.include?("reqd-sub-group-size"))
      raise FlatUnsupported, "a dynamic exception specification or a device's work-group"
    end
    raise FlatUnsupported, "a device module" if inline && !prune && text.include?("__nfcxx_sycl_entry_")

    times.lap("load")
    if prune && ENV["NFCXX_IR_FLAT_PREFILTER"] != "0"
      filter = FlatPrefilter.new
      filter.jobs = split.jobs
      filter.lanes_min = ir.lanes_min if ir.lanes_min
      used = filter.run(text)
      text = used unless nil == used
    end
    times.lap("prefilter")
    forms = ir.read_lanes(text, split.jobs).forms
    text = nil
    times.lap("read")
    # the order of pathb-ir-opt.rb's main, which says why
    eh = FlatEh.new(ir)
    forms = FlatPrune.new(ir).run(forms, report) if prune
    times.lap("prune")
    if merge
      forms = FlatMerge.new(ir).run(forms, report)
      times.lap("merge")
      forms = FlatPrune.new(ir).run(forms, report) if prune
      times.lap("prune")
    end
    forms = eh.strip(forms, report) if strip
    times.lap("strip")
    pass.jobs = split.jobs
    forms = pass.run(forms, report) if inline
    times.lap("inline")
    forms = forms.reject { |f| f.form?(0, :function) && dropped[ir.syms[f.op[1]]] } if dropped
    forms = FlatPrune.new(ir).run(forms, false) if prune && inline
    times.lap("prune")
    if hoist
      hoister = FlatHoist.new(ir)
      hoister.jobs = split.jobs
      forms = hoister.run(forms, report)
    end
    times.lap("hoist")
    forms = eh.strip(forms, report) if strip && inline
    forms = eh.drop_guards(forms, report) if strip
    times.lap("strip")
    forms = FlatPrune.new(ir).run(forms, report) if prune && inline
    times.lap("prune")
    forms = eh.shrink(forms, report) if shrink
    times.lap("shrink")
  rescue FlatError => e
    $stderr.write("error: #{e.message}\n")
    return 1
  rescue FlatUnsupported => e
    $stderr.write("pathb-ir-flat: not supported here: #{e.message}\n")
    return 3
  end
  if split.parts > 1 && split.prefix
    n = split.run(forms)
    times.lap("parts")
    if n > 1
      File.write("#{split.prefix}.count", "#{n}\n")
      times.total
      return 0
    end
  end
  forms.each_with_index do |f, i|
    forms[i] = nil     # (written, it is garbage)
    $stdout.write(ir.show(+"", f) << "\n")
  end
  times.lap("write")
  times.total
  0
end

unless $pathb_ir_flat_lib
  rc = flat_main(ARGV)
  exit(rc) if rc != 0
end
