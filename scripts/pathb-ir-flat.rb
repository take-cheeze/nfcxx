#!/usr/bin/env ruby
# frozen_string_literal: true

# The Path B IR text as flat arrays, and the first pass written on them: --prune-unused of scripts/pathb-ir-opt.rb, with the same
# output byte for byte (tests/pathb-ir-flat/run.sh compares them). docs/notes/pathb-ir-flat.md has the layout and the measurements.
#
#   scripts/pathb-ir-flat.rb --prune-unused [--report] [FILE.ir | -]
#
# pathb-ir-opt.rb holds the IR as nested Arrays of Strings: an object for every form and for every atom. Here a module is two
# parallel Arrays, one entry per node, in the order of the text:
#   op[i]    a form: its head, a Symbol (:load), or nil when it has none (an empty form, or one that starts with a form, a name or
#            a number); an atom: a word is a Symbol too (int, volatile), anything else (a quoted name, a register, a number) an
#            Integer, the index of its text in names
#   last[i]  a form: the index just past its last node, so last[i] skips it; an atom: 0
# The head of a form is not a node of its own. The children of the form at i start at i + 1, and the next sibling of a child j is
# at last[j], or j + 1 for an atom. A walk over all the nodes below a form is a loop from i + 1 to last[i], with no recursion.
#
# It keeps to the Ruby that mrbbc compiles (the driver's helpers): no Regexp, no Marshal.

class FlatError < StandardError; end

class FlatIR
  attr_reader :op, :last, :tops, :names

  def initialize
    @op = []
    @last = []
    @tops = []     # the index of each top-level form (or atom)
    @names = []    # the text of the atoms that are not words
    @short = {}    # an atom of up to 7 bytes, as the Integer of its bytes -> its op
    @long = {}     # a longer atom's text -> its op
  end

  # Whether the atom's first byte makes it a word: a letter or an underscore.
  def word_byte?(b)
    (b >= 97 && b <= 122) || (b >= 65 && b <= 90) || b == 95
  end

  def make_atom(s)
    return s.to_sym if word_byte?(s.getbyte(0))

    @names << s
    @names.length - 1
  end

  # Reads a module's text. The atoms are looked up by their bytes: a short one (most are) makes no String.
  def read(text)
    op = @op
    last = @last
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
        @tops << op.length if open.empty?
        open << op.length
        op << nil
        last << 0
        head = true
        i += 1
      elsif b == 41    # )
        raise FlatError, "unbalanced ')' in IR" if open.empty?

        last[open.pop] = op.length
        head = false
        i += 1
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
        if head && atom.is_a?(Symbol)
          op[op.length - 1] = atom
        else
          @tops << op.length if open.empty?   # (a comment of a hand-written file: kept as it is)
          op << atom
          last << 0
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
    a.is_a?(Symbol) ? a.name : @names[a]
  end

  # The form at i, appended to buf as pathb-ir-opt.rb's show_to writes it: one space between the children.
  def show(buf, i)
    op = @op
    last = @last
    names = @names
    return buf << atom_text(op[i]) if last[i] == 0

    ends = []
    stop = last[i]
    close = stop    # the end of the innermost open form
    first = true
    while i < stop
      while i == close
        buf << ")"
        close = ends.pop
      end
      buf << " " unless first
      a = op[i]
      if last[i] != 0
        buf << "("
        ends << close
        close = last[i]
        if a.nil?
          first = true
        else
          buf << a.name
          first = false
        end
      else
        buf << (a.is_a?(Symbol) ? a.name : names[a])
        first = false
      end
      i += 1
      # an empty form closes at once
      while i == close && i < stop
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

# --prune-unused (prune_pass of pathb-ir-opt.rb with UNUSED_ROOTS): the functions, globals and data that a definition of external
# linkage reaches by name. A name is a number here (sym), the same for "f", $"f", &"f" and @"f".
class FlatPrune
  def initialize(ir)
    @ir = ir
    @sym = []       # an atom's index in names -> the number of the name it quotes, or -1
    @texts = []     # the number of a name -> its text
    @number = {}
    ir.names.each { |s| @sym << quoted_number(s) }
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

  def quoted_number(s)
    b = s.getbyte(0)
    if b == 34
      number_of(s.byteslice(1, s.bytesize - 2))
    elsif (b == 36 || b == 38 || b == 64) && s.getbyte(1) == 34
      number_of(s.byteslice(2, s.bytesize - 3))
    else
      -1
    end
  end

  # The number of the name in the atom at i, or -1.
  def name_at(i)
    a = @ir.op[i]
    a.is_a?(Symbol) || a.nil? || @ir.last[i] != 0 ? -1 : @sym[a]
  end

  # external_root? of pathb-ir-opt.rb, of the form at i
  def external_root?(i)
    op = @ir.op
    last = @ir.last
    return false if op[i] == :data

    local = false
    j = i + 2
    stop = last[i]
    while j < stop
      if last[j] != 0
        h = op[j]
        return true if h == :constructor || h == :destructor || h == :thread || h == :used

        if h == :weak
          k = j + 1
          return true if k < last[j] && (last[k] != 0 ? last[k] : k + 1) == last[j]   # (weak attr)

          local = true
        elsif h == :static
          local = true
        end
        j = last[j]
      else
        j += 1
      end
    end
    !local
  end

  # The names that an x87 thunk's symbol reaches (see prune_pass): [the symbol, the name it keeps], or nil
  def thunk(i)
    k = @ir.op[i + 1]
    f = @texts[name_at(i + 2)]
    if k == :entry || k == :entryc
      [f, "__nfcxx_ldr_" + f]
    elsif k == :call || k == :callc
      ["__nfcxx_x87c_" + f, f]
    elsif k == :callv || k == :callvc
      a = @ir.atom_text(@ir.op[i + 3])
      tail = name_at(i + 3) >= 0 ? "_A" + a.byteslice(1, a.bytesize - 2) + "R" + @ir.atom_text(@ir.op[i + 4])
                                 : "_I" + a + "S" + @ir.atom_text(@ir.op[i + 4]) + "V" + @ir.atom_text(@ir.op[i + 5])
      ["__nfcxx_x87cv_" + f + tail, f]
    end
  end

  # The top-level forms that stay.
  def run(report)
    op = @ir.op
    last = @ir.last
    sym = @sym
    defs = []      # the number of a name -> the form that defines it (the last one), or nil
    order = []     # the numbers of the names that have one
    keeps = {}     # the number of a thunk's symbol -> the number of the name it keeps
    queue = []
    @ir.tops.each do |i|
      next if last[i] == 0

      h = op[i]
      if h == :function || h == :global || h == :data
        s = name_at(i + 1)
        order << s if defs[s].nil?
        defs[s] = i
      elsif h == :"x87-thunk"
        t = thunk(i)
        keeps[number_of(t[0])] = number_of(t[1]) if t
      elsif h == :alias && i + 2 < last[i]
        queue << name_at(i + 2)    # an alias is kept, so its target is
      end
    end
    prefixes = {}  # the names of the external functions, for the vtables
    order.each do |s|
      next unless external_root?(defs[s])

      queue << s
      prefixes[@texts[s]] = true if op[defs[s]] == :function
    end
    order.each { |s| queue << s if vtable_root?(@texts[s], prefixes) }
    seen = []
    kept = 0
    until queue.empty?
      s = queue.pop
      next if s < 0 || seen[s]

      seen[s] = true
      kept += 1
      t = keeps[s]
      queue << t if t
      i = defs[s]
      next if i.nil?

      stop = last[i]
      j = i + 2
      while j < stop
        a = op[j]
        if a.is_a?(Integer)
          c = sym[a]
          queue << c if c >= 0 && !seen[c] && (defs[c] || keeps[c])
        end
        j += 1
      end
    end
    if report
      $stderr.write("pathb-ir-flat: kept #{kept} of #{order.length} functions and objects\n")
    end
    @ir.tops.select do |i|
      h = op[i]
      last[i] == 0 || (h != :function && h != :global && h != :data) || seen[name_at(i + 1)]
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

def flat_main(argv)
  file = nil
  prune = false
  report = false
  argv.each do |a|
    if a == "--prune-unused" then prune = true
    elsif a == "--report" then report = true
    else file = a
    end
  end
  unless prune
    $stderr.write("usage: pathb-ir-flat.rb --prune-unused [--report] [FILE.ir | -]\n")
    return 1
  end
  begin
    ir = FlatIR.new.read(file.nil? || file == "-" ? $stdin.read : File.read(file))
    tops = FlatPrune.new(ir).run(report)
  rescue FlatError => e
    $stderr.write("error: #{e.message}\n")
    return 1
  end
  tops.each { |i| $stdout.write(ir.show(+"", i) << "\n") }
  0
end

unless $pathb_ir_flat_lib
  rc = flat_main(ARGV)
  exit(rc) if rc != 0
end
