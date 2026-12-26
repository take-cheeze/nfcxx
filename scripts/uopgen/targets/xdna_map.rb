# frozen_string_literal: true

# Element-wise kernels of the XDNA2 chain (xdna_chain.rb's [:map, expr]) from an expression: C++ for the core, and an
# interpreter of the same steps for the tests.  docs/notes/uop-xdna-chain.md
#
# An expression is "a", "b" (the matmul's result, or its first and second half), a number, or [op, args..]:
#   + - * / neg abs exp max min, and what FUNCS defines from them. from_shared makes one of a tree of ../expr.rb.
# A kernel works on 64 lanes: a multiply-add of fp32 (three bf16 products) is the multiplier's width and a call of its own
# (fma64: inlined, they spill); everything else is 16 lanes wide and cheap, and is fused into loops between the calls.
# Values that live across a loop or a call are in buffers of 64 floats on the stack.
module UopGen
  module XdnaMap
    class Error < StandardError; end

    FREE_BUFFERS = 4 # that the core's stack (xdna_chain.rb's STACK) has room for
    LOG2E = 1.4426950408889634
    LN2 = 0.6931471805599453
    # 2^(t / ln 2) on |t| <= ln 2 (a round to nearest leaves half of that), 5e-6
    EXP = [0.00819143187, 0.0426435843, 0.166809916, 0.499833494, 0.999980986, 1.00000393].freeze

    FUNCS = {
      "sigmoid" => ->(b, x) { b.sigmoid(x) },
      "silu" => ->(b, x) { b.mul(b.sigmoid(x), x) },
      # x (1 + tanh u) / 2 = x sigmoid(2 u), u = sqrt(2 / pi) (x + 0.044715 x^3)
      "gelu_tanh" => lambda { |b, x|
        k = 2 * Math.sqrt(2 / Math::PI)
        b.mul(b.sigmoid(b.mul(b.add(b.mul(b.mul(x, x), b.num(0.044715 * k)), b.num(k)), x)), x)
      },
      # x P(x), P the normal distribution: P(-|x|) = e^(-x^2 / 2) t q(t), t = 1 / (1 + 0.2316419 |x|) (Abramowitz and
      # Stegun 26.2.17, 7.5e-8)
      "gelu" => lambda { |b, x|
        t = b.inv(b.add(b.mul(b.abs(x), b.num(0.2316419)), b.num(1.0)))
        p = b.poly(t, [1.330274429, -1.821255978, 1.781477937, -0.356563782, 0.319381530, 0.0].map { |c| c / Math.sqrt(2 * Math::PI) })
        p = b.mul(b.exp(b.mul(b.mul(x, x), b.num(-0.5))), p)
        b.mul(b.sel(x, b.add(b.neg(p), b.num(1.0)), p), x)
      },
      "relu" => ->(b, x) { b.max(x, 0.0) },
      # sign(x) (1 - e) / (1 + e), e = exp(-2 |x|): 1 - 2 e / (1 + e)
      "tanh" => lambda { |b, x|
        e = b.exp(b.mul(b.abs(x), b.num(-2.0)))
        t = b.add(b.mul(b.mul(e, b.inv(b.add(e, b.num(1.0), fuse: false))), b.num(-2.0)), b.num(1.0))
        b.sel(x, t, b.neg(t))
      }
    }.freeze

    # op: :a :b (memory) :const; :fma (args[0] * args[1] + c); light: :abs :sum (args with the signs c) :addc (c[0] * x +
    # c[1]) :max :min (with c) :round (to an int32) :frac (v - k) :pow2 (of k) :rinv (approximate 1 / x) :sel (args[0] >= 0
    # ? args[1] : args[2])
    Node = Struct.new(:id, :op, :args, :c)

    # values are [sign, node]: a sign costs nothing until something light takes it
    class Builder
      attr_reader :nodes

      def initialize = @nodes = {}

      def node(op, args = [], c = nil)
        @nodes[[op, args.map(&:id), c]] ||= Node.new(@nodes.size, op, args, c)
      end

      def leaf(x) = [1, node(x)]
      def num(c) = [1, node(:const, [], c.to_f)]
      def neg(x) = x[1].op == :const ? num(-x[1].c) : [-x[0], x[1]]
      def const(x) = x[1].op == :const ? x[0] * x[1].c : nil

      def mul(x, y)
        cx, cy = const(x), const(y)
        return num(cx * cy) if cx && cy

        [x[0] * y[0], node(:fma, [x[1], y[1]].sort_by { |n| n.op == :const ? 1 : 0 }, 0.0)]
      end

      # fuse: a product plus a constant is one step (not worth it if the product is needed too)
      def add(x, y, fuse: true)
        cx, cy = const(x), const(y)
        return num(cx + cy) if cx && cy
        return add(y, x, fuse: fuse) if cx
        return [1, node(:sum, [x[1], y[1]], [x[0], y[0]])] unless cy
        return [x[0], node(:fma, x[1].args, x[0] * cy)] if fuse && x[1].op == :fma && x[1].c.zero?
        [1, node(:addc, [x[1]], [x[0], cy])]
      end

      def plain(x) = x[0] == 1 ? x[1] : node(:addc, [x[1]], [-1, 0.0])
      def abs(x) = [1, node(:abs, [x[1]])]
      def max(x, c) = [1, node(:max, [plain(x)], c)]
      def min(x, c) = [1, node(:min, [plain(x)], c)]

      # op: "max" or "min" of two values
      def larger(op, x, y)
        cx, cy = const(x), const(y)
        return num([cx, cy].public_send(op)) if cx && cy
        return larger(op, y, x) if cx
        return public_send(op, x, cy) if cy
        d = add(x, neg(y))
        op == "max" ? sel(d, x, y) : sel(d, y, x)
      end

      def sel(cond, x, y)
        return neg(sel(cond, neg(x), neg(y))) if x[0] == -1 && y[0] == -1

        [1, node(:sel, [cond, x, y].map { |v| plain(v) })]
      end

      def poly(t, cs) = cs[1..].reduce(num(cs[0])) { |p, c| add(mul(p, t), num(c)) }

      # 2^n p(f), f = x - n ln 2; 0 (e^-87) below, and no more than 2^127
      def exp(x, top: 127.0)
        v = max(mul(x, num(LOG2E)), -126.0)
        v = min(v, top) if top
        k = node(:round, [v[1]])
        f = mul([1, node(:frac, [v[1], k])], num(LN2))
        mul(poly(f, EXP), [1, node(:pow2, [k])])
      end

      # a Newton step: r (2 - x r) = -(r (x r - 2))
      def inv(x)
        p = plain(x)
        r = [1, node(:rinv, [p])]
        neg(mul(add(mul([1, p], r), num(-2.0)), r))
      end

      # from e = exp(-|x|): 1 / (1 + e), or e times that below 0
      def sigmoid(x)
        e = exp(neg(abs(x)), top: nil)
        r = inv(add(e, num(1.0), fuse: false))
        sel(x, r, mul(e, r))
      end

      def build(e)
        return num(e) if e.is_a?(Numeric)
        return leaf(e.to_sym) if %w[a b].include?(e.to_s)
        raise Error, "#{e.inspect}: not an expression" unless e.is_a?(Array) && e.size > 1

        op, *args = e
        op = op.to_s
        x, y = args.map { |a| build(a) }
        n = { "+" => 2, "-" => 2, "*" => 2, "/" => 2, "max" => 2, "min" => 2, "neg" => 1, "abs" => 1, "exp" => 1 }[op] || (1 if FUNCS.key?(op))
        raise Error, "unknown function #{op}" unless n
        raise Error, "#{op} takes #{n} arguments, not #{args.size}" unless args.size == n

        case op
        when "+" then add(x, y)
        when "-" then add(x, neg(y))
        when "*" then mul(x, y)
        when "/" then const(y) ? mul(x, num(1.0 / const(y))) : mul(x, inv(y))
        when "max", "min" then larger(op, x, y)
        when "neg", "abs", "exp" then public_send(op, x)
        else FUNCS[op].call(self, x)
        end
      end
    end

    # steps: [:fma, node] or [:loop, [nodes]]; slot: node -> its buffer; out: [sign, node], stored as bf16 by the last loop
    Program = Struct.new(:steps, :slot, :buffers, :out, :loads)

    module_function

    SHARED = { add: "+", sub: "-", mul: "*", div: "/", max: "max", min: "min", neg: "neg", exp: "exp", sigmoid: "sigmoid" }.freeze

    # A tree of ../expr.rb as an expression of this file; operands that are one already stay
    def from_shared(e)
      return e unless e.is_a?(Array) && e[0].is_a?(Symbol)
      case e[0]
      when :in then %w[a b].fetch(e[1]) { raise Error, "operand #{e[1]}" }
      when :const then e[1]
      else [SHARED.fetch(e[0]) { raise Error, "#{e[0]} on this chip" }, *e[1..].map { |a| from_shared(a) }]
      end
    end

    # stack bytes of these kernels beyond FREE_BUFFERS
    def stack(exprs) = 256 * ((exprs.map { |e| compile(e).buffers } + [FREE_BUFFERS]).max - FREE_BUFFERS)

    def inputs(e) = e.is_a?(Array) ? e[1..].flat_map { |x| inputs(x) }.uniq.sort : [e.to_s] & %w[a b]

    def compile(expr)
      raise Error, "#{expr.inspect} takes #{inputs(expr).inspect}: \"a\", or \"a\" and \"b\"" unless [%w[a], %w[a b]].include?(inputs(expr))

      out = Builder.new.build(expr)
      raise Error, "#{expr.inspect} is a constant" if out[1].op == :const

      # constants in the loop before save loops, and may cost buffers
      early, late = [true, false].map { |e| schedule(out, e) }
      early.buffers <= [late.buffers, FREE_BUFFERS].max ? early : late
    end

    def schedule(out, early)
      order = []
      seen = {}
      height = Hash.new { |h, n| h[n] = n.args.empty? ? 0 : 1 + n.args.map { |a| h[a] }.max }
      visit = lambda do |n|
        next if seen[n.id] || memory?(n)

        seen[n.id] = true
        n.args.each_with_index.sort_by { |a, i| [-height[a], i] }.each { |a, _| visit[a] }
        order << n
      end
      visit[out[1]]
      steps = []
      at = {} # node id -> its step
      order.each do |n|
        # a light op of values of an earlier loop goes there: its result is kept instead of its operand
        back = if n.op == :pow2 then at[n.args[0].id]
               elsif early && n.op == :const then steps.rindex { |k, _| k == :loop }
               end
        if n.op == :fma
          steps << [:fma, n]
        elsif back
          steps[back][1] << n
        elsif steps.last && steps.last[0] == :loop
          steps.last[1] << n
        else
          steps << [:loop, [n]]
        end
        at[n.id] = back || (steps.size - 1)
      end
      steps << [:loop, []] unless steps.last && steps.last[0] == :loop # for the store
      allocate(steps, at, out)
    end

    def memory?(n) = %i[a b].include?(n.op)

    def allocate(steps, at, out)
      last = {} # node id -> the last other step that reads it
      steps.each_with_index do |(kind, x), i|
        (kind == :fma ? [x] : x).flat_map(&:args).each { |a| last[a.id] = i if at[a.id] != i }
      end
      last[out[1].id] = steps.size - 1 if at[out[1].id] != steps.size - 1
      slot = {}
      free = []
      count = 0
      loads = steps.each_with_index.map do |(kind, x), i|
        defs = kind == :fma ? [x] : x
        used = defs.flat_map(&:args)
        used << out[1] if i == steps.size - 1
        ext = used.uniq.reject { |a| at[a.id] == i }
        ext.each { |a| free.unshift(slot[a.id]) if !memory?(a) && last[a.id] == i }
        defs.each do |n|
          next unless last[n.id]
          raise Error, "an integer lives across a loop" if n.op == :round

          slot[n.id] = free.shift || (count += 1) - 1
        end
        ext
      end
      Program.new(steps, slot, count, out, loads)
    end

    # ---- C++ (rows_chain.cc has fma64, v16, a16)
    def lit(c)
      s = format("%.9g", c)
      "#{s.match?(/[.e]/) ? s : "#{s}.0"}f"
    end

    def light(n)
      x, y, z = n.args.map { |a| "e#{a.id}" }
      zero = "aie::zeros<float, 16>()"
      case n.op
      when :const then "aie::broadcast<float, 16>(#{lit(n.c)})"
      when :abs then "aie::abs(#{x})"
      when :sum then { [1, 1] => "aie::add(#{x}, #{y})", [1, -1] => "aie::sub(#{x}, #{y})", [-1, 1] => "aie::sub(#{y}, #{x})",
                       [-1, -1] => "aie::sub(aie::sub(#{zero}, #{x}), #{y})" }[n.c]
      when :addc
        if n.c[0] == 1 then "aie::add(#{x}, #{lit(n.c[1])})"
        else n.c[1].zero? ? "aie::sub(#{zero}, #{x})" : "aie::sub(#{lit(n.c[1])}, #{x})"
        end
      when :max, :min then "aie::#{n.op}(#{x}, #{lit(n.c)})"
      when :round then "aie::to_fixed<int32>(#{x}, 0)"
      when :frac then "aie::sub(#{x}, aie::to_float<float>(#{y}, 0))"
      when :pow2 then "aie::upshift(aie::add(#{x}, 127), 23).cast_to<float>()"
      when :rinv then "aie::inv(#{x})"
      when :sel then "aie::select(#{z}, #{y}, aie::ge(#{x}, 0.0f))"
      end
    end

    def emit(prog, name)
      at = ->(n) { memory?(n) ? (n.op == :a ? "s" : "s + GSZ") : "t#{prog.slot[n.id]}" }
      l = ["static void #{name}(const float *s, bfloat16 *d) {"]
      l << "  alignas(64) float #{Array.new(prog.buffers) { |i| "t#{i}[64]" }.join(", ")};" if prog.buffers.positive?
      l << "  for (int b = 0; b < NT / 4; b++, s += 64, d += 64) {  // 4 tokens; the output stays behind the input"
      prog.steps.each_with_index do |(kind, x), i|
        if kind == :fma
          l << "    fma64(#{at[x]}, #{at[x.args[0]]}, #{at[x.args[1]]}, #{lit(x.c)});"
          next
        end
        l << "    for (int i = 0; i < 64; i += 16) {"
        prog.loads[i].each { |n| l << "      v16 e#{n.id} = aie::load_v<16>(#{at[n]} + i);" }
        x.each { |n| l << "      #{n.op == :round ? "aie::vector<int32, 16>" : "v16"} e#{n.id} = #{light(n)};" }
        x.each { |n| l << "      aie::store_v(t#{prog.slot[n.id]} + i, e#{n.id});" if prog.slot[n.id] }
        if i == prog.steps.size - 1
          o = "e#{prog.out[1].id}"
          l << "      a16 r;" << "      r.from_vector(#{prog.out[0] == 1 ? o : "aie::sub(aie::zeros<float, 16>(), #{o})"});"
          l << "      aie::store_v(d + i, r.to_vector<bfloat16>());"
        end
        l << "    }"
      end
      l << "  }" << "}"
      l.join("\n")
    end

    # the header that rows_chain.cc includes: a function an expression, MAP_CASES picks one by its number
    def source(exprs)
      progs = exprs.map { |e| compile(e) }
      out = ["// generated by scripts/uopgen/targets/xdna_map.rb"]
      progs.each_with_index { |p, i| out << "// #{exprs[i].to_s}" << emit(p, "map#{i}") }
      "#{[*out, calls(progs.size)].join("\n")}\n"
    end

    def calls(n)
      c = Array.new(n) { |i| i == n - 1 ? "map#{i}(s, d);" : "if (fn == #{i}) map#{i}(s, d); else " }
      "#define MAP_CALL(fn, s, d) #{c.empty? ? "(void)0;" : c.join}"
    end

    # ---- the steps on numbers, with the buffers that emit() uses: one lane, fp32 and bf16 as the core has them
    def f32(x) = [x].pack("e").unpack1("e")

    def bf16(x)
      u = [x].pack("e").unpack1("V")
      [((u + 0x7FFF + ((u >> 16) & 1)) >> 16) << 16].pack("V").unpack1("e")
    end

    def run(prog, a, b = nil)
      mem = Array.new(prog.buffers)
      get = ->(n) { memory?(n) ? (n.op == :a ? a : b) : mem.fetch(prog.slot.fetch(n.id)) }
      v = {}
      prog.steps.each_with_index do |(kind, x), i|
        if kind == :fma
          p, q = x.args.map { |n| get[n] }
          ph, qh = bf16(p), bf16(q)
          mem[prog.slot[x.id]] = f32(f32(x.c) + ph * qh + ph * bf16(f32(q - qh)) + bf16(f32(p - ph)) * qh)
          next
        end
        v = prog.loads[i].to_h { |n| [n.id, get[n]] }
        x.each do |n|
          p, q, r = n.args.map { |m| v.fetch(m.id) }
          y = case n.op
              when :const then n.c
              when :abs then p.abs
              when :sum then n.c[0] * p + n.c[1] * q
              when :addc then n.c[0] * p + n.c[1]
              when :max then [p, n.c].max
              when :min then [p, n.c].min
              when :round then p.round(half: :even)
              when :frac then p - q
              when :pow2 then 2.0**p
              when :rinv then bf16(f32(1 / p))
              when :sel then p >= 0 ? q : r
              end
          v[n.id] = n.op == :round ? y : f32(y)
        end
        x.each { |n| mem[prog.slot[n.id]] = v[n.id] if prog.slot[n.id] }
      end
      bf16(prog.out[0] * v.fetch(prog.out[1].id))
    end
  end
end
