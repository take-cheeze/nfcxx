# frozen_string_literal: true

# The vector helpers of Path B (docs/notes/pathb-vectors.md): the front end lists, in the file NFCXX_IR_VEC_HELPERS names,
# the GNU vector typedefs (lines "T<TAB>typedef ...;") and the helpers (lines "H<TAB>NAME<TAB>TARGETS<TAB>PROTOTYPE<TAB>STATEMENT")
# that the IR calls (be/nfcxx_ir.c, ir_vh_call). They are compiled here as C++ by the C++ compiler, one weak hidden function
# each, with the target options of the routine they came from.
#
# A built-in operand that the instruction encodes (an immediate) must be a constant for gcc. The front end writes a constant
# operand into the statement, but an immediate that reaches the helper as a parameter (an <immintrin.h> function called with
# a run-time value, which gcc would have folded after inlining) is refused by gcc: "the last argument must be an 8-bit
# immediate". The helper then becomes a switch over every value of those bits, each case the built-in with that constant,
# and the unit is compiled again.
module PathbVecHelpers
  ORDINALS = { "first" => 0, "second" => 1, "third" => 2, "fourth" => 3, "fifth" => 4, "sixth" => 5, "seventh" => 6 }.freeze
  MAX_CASES = 4096

  Helper = Struct.new(:name, :targets, :proto, :stmt, :switches)

  # The arguments of the built-in call in a statement ("*d = __builtin_x((*a0), a1);"): [prefix, [args], suffix], or nil.
  def self.split_call(stmt)
    open = stmt.index("__builtin_")
    return nil if open.nil?
    open = stmt.index("(", open)
    return nil if open.nil?
    args = []
    depth = 0
    cur = +""
    i = open + 1
    while i < stmt.length
      c = stmt[i]
      if c == "(" then depth += 1
      elsif c == ")"
        if depth.zero?
          args << cur.strip unless cur.strip.empty? && args.empty?
          return [stmt[0..open], args, stmt[i..]]
        end
        depth -= 1
      elsif c == "," && depth.zero?
        args << cur.strip
        cur = +""
        i += 1
        next
      end
      cur << c
      i += 1
    end
    nil
  end

  def self.arg_index(nargs, ordinal)
    return nargs - 1 if ordinal == "last"
    return nargs - 2 if ordinal == "next to last"
    ORDINALS[ordinal]
  end

  # The body of a helper: its statement, or a switch over the immediates found so far.
  def self.body(h)
    return h.stmt if h.switches.empty?
    pre, args, post = split_call(h.stmt)
    combos = [[]]
    h.switches.each { |idx, bits| combos = combos.flat_map { |c| (0...(1 << bits)).map { |v| c + [[idx, v]] } } }
    sel = h.switches.map { |idx, bits| "((unsigned)(#{args[idx]}) & #{(1 << bits) - 1}u)" }
    key = sel.each_with_index.map { |s, k| k.zero? ? s : "(#{s} << #{h.switches.values[0...k].sum})" }.join(" | ")
    cases = combos.map do |c|
      a = args.dup
      v = 0
      shift = 0
      c.each do |idx, val|
        a[idx] = val.to_s
        v |= val << shift
        shift += h.switches[idx]
      end
      "case #{v}u: { #{pre}#{a.join(", ")}#{post} } break;"
    end
    "switch (#{key}) { #{cases.join(" ")} default: __builtin_unreachable(); }"
  end

  # Compiles the helpers of the list into tmp/vh.o: [path, nil], [nil, nil] when the list has none, or [nil, reason] when
  # the C++ compiler refuses them.
  def self.build(list, tmp, cxx = "c++")
    return [nil, nil] unless File.file?(list)
    types = []
    helpers = []
    # (the file's lines from File.read, not File.foreach: the compiled pathb-cc, scripts/nfcxx-mrbbc.rb, takes this form)
    File.read(list).each_line do |l|
      f = l.chomp.split("\t", -1)
      if f[0] == "T" then types << f[1]
      elsif f[0] == "H" && f.length >= 5 then helpers << Helper.new(f[1], f[2], f[3], f[4], {})
      end
    end
    return [nil, nil] if helpers.empty?
    src = File.join(tmp, "vh.cc")
    obj = File.join(tmp, "vh.o")
    err = File.join(tmp, "vh.err")
    pe = cxx.include?("mingw")
    8.times do
      line_of = {}
      text = +"// Path B vector helpers (docs/notes/pathb-vectors.md)\n"
      types.each { |t| text << t << "\n" }
      text << "extern \"C\" {\n"
      helpers.each do |h|
        # Windows (PE): a COMDAT function, as gcc writes an inline one: a weak symbol of a COFF object is not one of many copies
        attrs = pe ? +"used" : +"weak, visibility(\"hidden\")"
        attrs << ", target(#{h.targets})" unless h.targets.empty?
        line_of[text.count("\n") + 1] = h
        text << "#{"inline " if pe}__attribute__((#{attrs})) #{h.proto} { #{body(h)} }\n"
      end
      text << "}\n"
      File.write(src, text)
      ok = system(cxx, "-x", "c++", "-std=gnu++17", "-O2", "-fPIC", "-w", "-flax-vector-conversions", "-fno-exceptions",
                  "-c", src, "-o", obj, err: err)
      return [obj, nil] if ok
      progress = false
      first = nil
      File.read(err).each_line do |e|
        next unless e.include?(": error: ")
        first ||= e.strip
        m = e.match(/:(\d+):\d+: error: the (.+?) argument must be an? (\d+)-bit immediate/)
        # (an element's number, as the last argument of __builtin_ia32_vec_ext_v8hi)
        sel = m.nil? ? e.match(/:(\d+):\d+: error: selector must be an integer constant in the range \[0, (\d+)\]/) : nil
        m = [nil, sel[1], "last", sel[2].to_i.to_s(2).size] if sel
        next if m.nil?
        h = line_of[m[1].to_i]
        next if h.nil?
        call = split_call(h.stmt)
        next if call.nil?
        idx = arg_index(call[1].length, m[2])
        next if idx.nil? || idx.negative? || h.switches.key?(idx) || call[1][idx] !~ /\Aa\d+\z/
        bits = m[3].to_i
        next if (1 << (h.switches.values.sum + bits)) > MAX_CASES
        h.switches[idx] = bits
        progress = true
      end
      return [nil, "vector helpers: #{first || "the C++ compiler failed"}"] unless progress
    end
    [nil, "vector helpers: too many rounds of immediates"]
  end
end

# Command line, for the test scripts that run the pipeline by hand (tests/pathb-eh-tables/run.sh):
#   ruby scripts/pathb-vec-helpers.rb LIST TMPDIR
# prints the helpers' object, prints nothing when LIST names no helper, or exits 3 with the reason.
if __FILE__ == $PROGRAM_NAME
  obj, why = PathbVecHelpers.build(ARGV.fetch(0), ARGV.fetch(1))
  if why
    warn why
    exit 3
  end
  puts obj if obj
end
