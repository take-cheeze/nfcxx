# frozen_string_literal: true

# The IL of the random programs (fuzz.rb, loops.rb) as C++, so that a C++ compiler says what they have to do:
#   ruby il-c.rb FILE.il > FILE.cpp
#
# A temporary is a variable, a block a label, a call goes through a pointer of the call's own type, and the exception tables are try blocks
# around the calls. Only the operations that those programs use; another one stops it. The program runs on this machine, whatever the target:
# compile with what `il-c.rb --flags [TARGET]` prints.
def flags(arch)
  words = arch.to_s.start_with?("i386", "csky", "mips", "rv32")
  ["-O1 -w -U_FORTIFY_SOURCE -fno-strict-aliasing -fwrapv -ffp-contract=off -frounding-math -fsignaling-nans -fno-builtin -fno-tree-vectorize",
   # the sign of the NaN that an operation makes, whether it takes that of an operand, and whether a conversion between float and double
   # does (RISC-V: not its instructions, but libgcc's functions do, which soft float uses)
   "-DOWN_NAN=#{arch.to_s.match?(/arm64|rv64|rv32/) ? 0 : 1} -DKEEP_NAN=#{arch.to_s.start_with?("rv") ? 0 : 1} -DKEEP_CONV=#{%w[rv64 rv32d].include?(arch.to_s) ? 0 : 1} -DFLUSH=#{arch == "csky_fpu" ? 1 : 0} -DSAT=#{arch.to_s.match?(/arm64/) ? 1 : arch == "rv64" ? 2 : 0}", ("-DWORDS -no-pie" if words)].compact.join(" ")
end

HEAD = <<~C
  #include <exception>
  #include <limits>
  #include <math.h>
  #include <stdint.h>
  #include <stdlib.h>
  #include <string.h>
  #define STR_(x) #x
  #define STR(x) STR_(x)
  #define NAME(x) __asm__(STR(__USER_LABEL_PREFIX__) x)
  typedef uint32_t w; typedef uint64_t l; typedef float s; typedef double d; typedef uintptr_t p;
  template <class T> static inline T get(p at) { T v; memcpy(&v, (void *)at, sizeof v); return v; }
  template <class T> static inline void put(p at, T v) { memcpy((void *)at, &v, sizeof v); }
  template <class T, class F> static inline T bits(F f) { T v; static_assert(sizeof v == sizeof f, ""); memcpy(&v, &f, sizeof v); return v; }
  // (SAT: the nearest number, and of a NaN 0, or 2: the largest)
  template <class T> static inline T nearest(double x, double lo, double hi) {
    typedef std::numeric_limits<T> N;
    return x != x ? SAT == 2 ? N::max() : 0 : x <= lo ? N::min() : x >= hi ? N::max() : (T)x;
  }
  static inline int64_t dtosi(double x) { if (SAT) return nearest<int64_t>(x, -0x1p63, 0x1p63); return x >= -0x1p63 && x < 0x1p63 ? (int64_t)x : INT64_MIN; }
  static inline uint64_t dtoui(double x) { if (SAT) return nearest<uint64_t>(x, 0, 0x1p64); int64_t r = dtosi(x); return r | (dtosi(x - 0x1p63) & r >> 63); }   // (what is out of the range: as x86-64's code)
  static inline uint32_t dtosiw(double x) { if (SAT) return (uint32_t)nearest<int32_t>(x, -0x1p31, 0x1p31); return x > -0x1p31 - 1 && x < 0x1p31 ? (uint32_t)(int32_t)x : 1u << 31; }
  static inline uint32_t dtouiw(double x) { return SAT ? nearest<uint32_t>(x, 0, 0x1p32) : (uint32_t)dtoui(x); }
  // a NaN as the machine makes it: its own, or that of an operand (which riscv64 does not keep)
  static inline s own(s) { return bits<s>(OWN_NAN ? 0xffc00000u : 0x7fc00000u); }
  static inline d own(d) { return bits<d>((l)(OWN_NAN ? 0xfff8 : 0x7ff8) << 48); }
  // csky_fpu: its operations on floats have 0 for a denormal one
  static inline d flush(d x) { return x; }
  static inline s flush(s x) { return FLUSH && fpclassify(x) == FP_SUBNORMAL ? copysignf(0, x) : x; }
  template <class T> static T result(T r, T a, T b) {
    if (r == r) return flush(r);
    if (!KEEP_NAN) return own(r);
    if (a != a) return a;
    if (b != b) return b;
    return own(r);
  }
  template <class T, class F> static T convert(F x) { return x == x || KEEP_CONV ? (T)x : own((T)0); }
  // Where addresses are words: the stack is an array, as the program is where words reach it.
  #ifdef WORDS
  static char room[1 << 22] __attribute__((aligned(16)));
  static size_t top;
  struct Mark { size_t at = top; ~Mark() { top = at; } };
  static inline p alloc(size_t n) { p r = (p)room + top; top += (n + 15) & ~(size_t)15; return r; }
  #define ALLOC(n) alloc(n)
  #else
  struct Mark {};
  #define ALLOC(n) (p)__builtin_alloca_with_align(n, 128)
  #endif
  // the exceptions: of an int or a long (type 1 or 2); what a landing pad gets
  struct Thrown { l value; int type; };
  static Thrown *take(l v, int type) { return new Thrown{v, type}; }
  static char y__ZTIi[1], y__ZTIl[1];
  static inline void raise(p e, p type) { if (type == (p)y__ZTIi) throw get<int>(e); throw (long)get<l>(e); }
C

class IlC
  SIZE = { "b" => 1, "h" => 2, "w" => 4, "l" => 8, "s" => 4, "d" => 8 }.freeze
  SIGNED = { "sb" => "int8_t", "ub" => "uint8_t", "sh" => "int16_t", "uh" => "uint16_t", "sw" => "int32_t", "uw" => "uint32_t" }.freeze
  BINARY = { "add" => "+", "sub" => "-", "mul" => "*", "and" => "&", "or" => "|", "xor" => "^" }.freeze
  ORDER = { "eq" => "==", "ne" => "!=", "lt" => "<", "le" => "<=", "gt" => ">", "ge" => ">=" }.freeze

  def initialize(text)
    @text = text
    @names = {}
    @out = []
  end

  def run
    functions = []
    lines = @text.lines.map { |t| t.sub(/^\s*#.*/, "").strip }.reject(&:empty?)
    until lines.empty?
      line = lines.shift
      if line.start_with?("data")
        data(line)
      elsif line =~ /\A(?:export )?function /
        body = lines.shift(lines.index("}") + 1)[0...-1]
        functions << [line, body]
      else
        stop(line)
      end
    end
    text = functions.map { |head, body| function(head, body) }
    "#{HEAD}#{@names.map { |n, c| "extern \"C\" char #{c}[] NAME(\"#{n}\");" unless n.start_with?("_ZTI", "__cxa_", "_Unwind_") }.compact.join("\n")}\n" \
      "#{@out.join("\n")}\n#{text.join("\n")}"
  end

  private

  def stop(what) = abort("il-c: #{what}")

  def symbol(name) = @names[name] ||= "y_#{name.gsub(/\W/, "_")}"

  def data(line)
    line =~ /\Adata \$([\w.]+) = (?:align (\d+) )?\{ (.*) \}\z/ or stop(line)
    name, align, items = $1, $2 || "8", $3
    bytes = +"".b
    items.scan(/([a-z]) ((?:"[^"]*"|[^,"])+)/) do |kind, values|
      if kind == "z" then bytes << "\0" * values.to_i
      else
        values.scan(/"([^"]*)"|(\S+)/) do |str, n|
          next bytes << eval("\"#{str}\"").b if str   # rubocop:disable Security/Eval (of our own generators)
          stop(line) unless n.match?(/\A-?\d+\z/)
          bytes << [n.to_i & ((1 << 64) - 1)].pack("Q<")[0, SIZE.fetch(kind)]
        end
      end
    end
    @out << "extern \"C\" unsigned char o_#{name}[#{bytes.bytesize}] NAME(\"#{name}\") __attribute__((aligned(#{align})));\n" \
            "unsigned char o_#{name}[#{bytes.bytesize}] = {#{bytes.delete("\0").empty? ? "" : bytes.bytes.join(",")}};"
    symbol(name)
  end

  def var(name) = "t_#{name[1..].gsub(/\W/, "_")}"
  def label(name) = "b_#{name[1..].gsub(/\W/, "_")}"

  # operand X as a value of class C
  def val(x, c)
    case x
    when /\A%/
      of = @cls.fetch(x)
      return var(x) if of == c
      return "(#{c})#{var(x)}" if %w[w l].include?(of) && %w[w l].include?(c)

      stop("#{x} (#{of}) as #{c}")
    when /\A\$([\w.]+)(?:\+(-?\d+))?\z/ then "(#{c})((p)#{symbol($1)}#{" + #{$2}" if $2})"
    when /\A([sd])_(.+)\z/ then stop("#{x} as #{c}") unless $1 == c
                                "(#{c})#{Float($2)}"
    when /\A-?\d+\z/
      n = x.to_i & ((1 << 64) - 1)
      case c
      when "w" then "#{n & 0xffffffff}u"
      when "l" then "#{n}ull"
      when "s" then "bits<s>(#{n & 0xffffffff}u)"
      else "bits<d>((l)#{n}ull)"
      end
    else stop(x)
    end
  end

  def int(x, c) = "(#{c == "w" ? "int32_t" : "int64_t"})#{val(x, c)}"
  def at(x) = "(p)#{val(x, @cls[x] || "l")}"

  def function(head, body)
    head =~ /\A(?:export )?function (?:([wlsd]) )?\$([\w.]+)\((.*)\) \{\z/ or stop(head)
    ret, name = $1, $2
    params = $3.split(", ").map(&:split)
    symbol(name)
    @cls = params.to_h { |c, t| [t, c] }
    body.each { |t| @cls[$1] = $2 if t =~ /\A(%[\w.]+) =([wlsd]) / }
    @phis = Hash.new { |h, k| h[k] = [] }   # of a block: [the temporary, its class, block => value]
    at = nil
    body.each do |t|
      at = t if t.start_with?("@")
      next unless t =~ /\A(%[\w.]+) =([wlsd]) phi (.*)\z/

      @phis[at] << [$1, $2, $3.split(", ").to_h(&:split)]
    end
    @types = {}
    @pads = {}
    @nothrow = %w[__cxa_begin_catch __cxa_end_catch __cxa_allocate_exception]
    pad = nil
    body.each do |t|
      case t
      when /\A@/ then pad = t
      when /\Aehtype (\d+) (\S+)/ then @types[$1] = $2
      when /\Aehpad (\d)(.*)\z/ then @pads[pad] = [$1 == "1", $2.split]
      end
    end
    @ret = ret
    @block = nil
    @unwind = nil
    fresh = @cls.keys - params.map(&:last)
    out = ["extern \"C\" #{ret || "void"} f_#{name}(#{params.map { |c, t| "#{c} #{var(t)}" }.join(", ")}) NAME(\"#{name}\");",
           "#{ret || "void"} f_#{name}(#{params.map { |c, t| "#{c} #{var(t)}" }.join(", ")}) {"]
    fresh.each { |t| out << "  #{@cls[t]} #{var(t)} = 0;" }
    @phis.each_value { |list| list.each { |t, c,| out << "  #{c} #{var(t)}_ = 0;" } }
    out << "  Mark mark; Thrown *thrown = 0; int selector = 0;"
    jumped = true
    body.each do |t|
      if t.start_with?("@")
        out << go(t) unless jumped
        jumped = false
        @block = t
        @unwind = nil
        out << "#{label(t)}:;"
        @phis[t].each { |v,| out << "  #{var(v)} = #{var(v)}_;" }
        next
      end
      out << "  #{line(t)}"
      jumped = t.match?(/\A(jmp|jnz|jtab|ret|hlt)\b/)
    end
    (out << "}").join("\n")
  end

  def go(to)
    moves = @phis[to].map { |v, c, from| "#{var(v)}_ = #{val(from.fetch(@block), c)};" }
    "{ #{moves.join(" ")} goto #{label(to)}; }"
  end

  def line(t)
    case t
    when /\Aehtype|\Aehnothrow| phi / then ""
    when /\Aehpad|\Aehunwind 0/   # (what is thrown by the calls behind it ends the program)
      @unwind = :terminate
      ""
    when /\Aehunwind (@\S+)/
      @unwind = $1
      ""
    when /\Ajmp (@\S+)\z/ then go($1)
    when /\Ajnz (\S+), (@\S+), (@\S+)\z/ then "if (#{val($1, "w")}) #{go($2)} else #{go($3)}"
    when /\Ajtab (\S+), (@\S+), (.*)\z/   # (the default first)
      of, rest = $2, $3.split(", ")
      "switch (#{val($1, "w")}) { #{rest.each_with_index.map { |b, k| "case #{k}: #{go(b)}" }.join(" ")} default: #{go(of)} }"
    when "ret" then @ret ? "return 0;" : "return;"
    when /\Aret (\S+)\z/ then "return #{val($1, @ret)};"
    when "hlt" then "abort();"
    when /\Astore([bhwlsd]) (\S+), (\S+)\z/
      kind, x, to = $1, $2, $3
      value = val(x, kind.tr("bh", "w"))
      "put(#{at(to)}, #{{ "b" => "(uint8_t)", "h" => "(uint16_t)" }[kind]}#{value});"
    when /\Ablit (\S+), (\S+), (\d+)\z/ then "memmove((void *)#{at($2)}, (void *)#{at($1)}, #{$3});"
    when /\Acall (.*)\z/ then call($1, nil, nil)
    when /\A(%[\w.]+) =([wlsd]) call (.*)\z/ then call($3, $1, $2)
    when /\A(%[\w.]+) =([wlsd]) (\w+)(?: (.*))?\z/ then "#{var($1)} = #{value($2, $3, ($4 || "").split(", "))};"
    else stop(t)
    end
  end

  def value(c, op, args)
    a, b = args
    if %w[s d].include?(c) && %w[add sub mul div].include?(op)
      x, y = [a, b].map { |v| "flush(#{val(v, c)})" }
      return "result<#{c}>(#{x} #{BINARY.fetch(op, "/")} #{y}, #{x}, #{y})"
    end
    case op
    when "add", "sub", "mul", "and", "or", "xor" then "#{val(a, c)} #{BINARY[op]} #{val(b, c)}"
    when "neg" then "-#{val(a, c)}"
    when "div" then "#{int(a, c)} / #{int(b, c)}"
    when "rem" then "#{int(a, c)} % #{int(b, c)}"
    when "udiv" then "#{val(a, c)} / #{val(b, c)}"
    when "urem" then "#{val(a, c)} % #{val(b, c)}"
    when "shl", "shr" then "#{val(a, c)} #{op == "shl" ? "<<" : ">>"} (#{val(b, "w")} & #{c == "w" ? 31 : 63})"
    when "sar" then "#{int(a, c)} >> (#{val(b, "w")} & #{c == "w" ? 31 : 63})"
    when "copy" then val(a, c)
    when "cast" then "bits<#{c}>(#{val(a, { "w" => "s", "l" => "d", "s" => "w", "d" => "l" }[c])})"
    when "exts" then "convert<d>(#{val(a, "s")})"
    when "truncd" then "convert<s>(#{val(a, "d")})"
    when /\Aext(\w\w)\z/ then "(#{c == "w" ? "int32_t" : "int64_t"})(#{SIGNED.fetch($1)})#{val(a, "w")}"
    when /\Aload([su][bhw])\z/ then "(#{c == "w" ? "int32_t" : "int64_t"})get<#{SIGNED.fetch($1)}>(#{at(a)})"
    when /\Aload([wlsd])\z/ then $1 == "w" && c == "l" ? "(int64_t)get<int32_t>(#{at(a)})" : "get<#{$1}>(#{at(a)})"
    when /\Aalloc(4|8|16)\z/
      "(#{c})ALLOC((size_t)#{val(a, @cls[a] || "l")})"
    when /\A([wl])tof\z/, /\As([wl])tof\z/ then "(#{c})#{int(a, $1)}"
    when /\Au([wl])tof\z/ then "(#{c})#{val(a, $1)}"
    when /\A([sd])tosi\z/ then c == "w" ? "dtosiw(#{val(a, $1)})" : "(l)dtosi(#{val(a, $1)})"
    when /\A([sd])toui\z/ then "(#{c})#{c == "w" ? "dtouiw" : "dtoui"}(#{val(a, $1)})"
    when "ehptr" then "(l)(p)thrown"
    when "ehsel" then "(l)selector"
    when /\Ac(u?)o([sd])\z/ then "#{"!" if $1.empty?}isunordered(#{val(a, $2)}, #{val(b, $2)})"
    when /\Ac([su]?)(eq|ne|lt|le|gt|ge)([wlsd])\z/
      sign, how, of = $1, $2, $3
      sign == "s" ? "#{int(a, of)} #{ORDER[how]} #{int(b, of)}" : "#{val(a, of)} #{ORDER[how]} #{val(b, of)}"
    else stop("#{op} #{args.join(", ")}")
    end
  end

  def call(text, to, cls)
    text =~ /\A(\S+?)\((.*)\)\z/ or stop(text)
    callee, args = $1, $2.split(", ").map(&:split)
    name = callee[1..]
    args.each { |k| k.delete("extern") }
    args.each { |k| stop(text) unless k == ["..."] || (k.length == 2 && k[0].match?(/\A[wlsd]\z/)) }
    set = to ? "#{var(to)} = " : ""
    given = args.reject { |k| k == ["..."] }.map { |c, x| val(x, c) }
    case callee
    when "$__cxa_allocate_exception" then return "#{set}(l)(p)malloc(#{given[0]});"
    when "$__cxa_begin_catch" then return "#{set}(l)(p)&((Thrown *)(p)#{given[0]})->value;"
    when "$__cxa_end_catch" then return ""
    when "$__cxa_throw" then code = "raise(#{given[0]}, #{given[1]})"
    when "$_Unwind_Resume" then return "{ Thrown *x = (Thrown *)(p)#{given[0]}; if (x->type == 1) throw (int)x->value; throw (long)x->value; }"
    else
      rest = args.index(["..."])   # (a variadic function's type has the parameters that are named)
      type = "#{cls || "void"} (*)(#{args[0..(rest || -1)].map { |k| k[0] }.join(", ")})"
      f = callee.start_with?("$") ? "(p)#{symbol(name)}" : "(p)#{val(callee, @cls.fetch(callee))}"
      code = "#{set}((#{type})#{f})(#{given.join(", ")})"
    end
    return "#{code};" if !@unwind || @nothrow.include?(name)

    return "try { #{code}; } catch (...) { std::terminate(); }" if @unwind == :terminate

    clean, clauses = @pads.fetch(@unwind)
    hands = [["int", 1, "$_ZTIi"], ["long", 2, "$_ZTIl"]].map do |c, n, sym|
      hit = clauses.find { |k| [sym, "0"].include?(@types.fetch(k)) }
      hit || clean ? "catch (#{c} x) { thrown = take((l)x, #{n}); selector = #{hit || 0}; }" : "catch (#{c} x) { throw; }"
    end
    "thrown = 0; try { #{code}; } #{hands.join(" ")} if (thrown) #{go(@unwind)}"
  end
end

if ARGV[0] == "--flags" then puts flags(ARGV[1])
else puts IlC.new(File.read(ARGV.fetch(0))).run
end
