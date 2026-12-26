# frozen_string_literal: true

# The element-wise kernels of xdna_map.rb as scheduled machine code (xdna_sched.rb) instead of C++: the same steps on 64
# lanes, but whole values stay in registers from one step to the next. docs/notes/uop-xdna-isa.md
#
#   void name(const float *a, const float *b, bfloat16 *d, int32_t blocks)   p0 p1 p2 r0; 64 values a block
#
# The result is assembler text; the compiler only assembles it.
require_relative "xdna_map"
require_relative "xdna_sched"

module UopGen
  module XdnaMapAsm
    P = %i[ll lh hl hh].freeze # the four 16-lane parts of an accumulator
    ONE = "y5"                 # 1.0 in bf16, for the splits
    FMA, ADD, ZERO, HALF = "r24", "r25", "r26", "r27" # modes of the 64-lane multiply-add and add, 0, -16 (a shift)
    SHIFT, NOSHIFT = "s2", "s3" # 23, 0
    MAGIC = 12_582_912.0       # 1.5 * 2^23: adding it rounds to an integer, kept in the low bits
    MAGIC_BITS = 0x4B400000
    # the registers a caller does not expect back, without the ones above
    POOL = { dm: 0..4, y: 0..4, x: 0..9, r: [*0..7, *16..23], l: [*0..3, *8..11] }.freeze

    Kernel = Struct.new(:name, :setup, :body, :tail, :pad, :frame, :words, :text)

    # The operations of one block
    class Body
      attr_reader :region, :slots

      def initialize(prog_out, keep, room = XdnaMap::FREE_BUFFERS)
        @room = room # buffers that the core's stack has
        @region = XdnaSched::Region.new(POOL)
        @out = prog_out
        @keep = keep # ids of nodes to put in memory and read again
        @val = {}    # node id -> accumulator
        @half = {}   # node id -> [high y, low y]
        @slot = {}   # node id -> buffer
        @slots = 0
        build
      end

      def op(...) = @region.op(...)
      def reg(k) = @region.reg(k)
      def bits(f) = [f].pack("e").unpack1("V")

      def number(v)
        r = reg(:r)
        s = v >= 1 << 31 ? v - (1 << 32) : v
        s.between?(-1024, 1023) ? op("mova #{r}, ##{s}", "movx #{r}, ##{s}", "mov #{r}, ##{s}") : op("movxm #{r}, ##{s}")
        r
      end

      def build
        order.each { |n| step(n) }
        store
        [["p0", 256], ["p1", 256], ["p2", 128]].each { |p, n| op "padda [#{p}], ##{n}", "paddb [#{p}], ##{n}" if p != "p1" || uses_b? }
      end

      def uses_b? = nodes.any? { |n| n.op == :b }

      def nodes
        seen = {}
        visit = ->(n) { seen[n.id] ? nil : (seen[n.id] = n; n.args.each(&visit)) }
        visit[@out[1]]
        seen.values
      end

      # deepest operand first, constants and memory where they are used
      def order
        height = Hash.new { |h, n| h[n] = n.args.empty? ? 0 : 1 + n.args.map { |a| h[a] }.max }
        out, seen = [], {}
        visit = lambda do |n|
          next if seen[n.id]
          seen[n.id] = true
          n.args.each_with_index.sort_by { |a, i| [-height[a], i] }.each { |a, _| visit[a] }
          out << n unless %i[a b const].include?(n.op)
        end
        visit[@out[1]]
        out
      end

      # where a node is in memory: [pointer, name of the memory, offset], or nil
      def home(n)
        return n.op == :a ? ["p0", :a, 0] : ["p1", :b, 0] if %i[a b].include?(n.op)
        ["sp", :stack, @slot[n.id] * 256] if @slot[n.id]
      end

      # offsets on the stack are from its top, which is only known at the end: %S is replaced there
      def addr(h, off) = h[0] == "sp" ? "[sp, #-#{FRAME_MAX - h[2] - off}]" : "[#{h[0]}, ##{h[2] + off}]"
      FRAME_MAX = 4096

      def load(n)
        h = home(n)
        v = reg(:dm)
        P.each_with_index { |p, i| op "vlda #{v[p]}, #{addr(h, 64 * i)}", mem: [h[1], h[2] + 64 * i, 64] }
        v
      end

      def fresh_slot(n)
        raise XdnaSched::Error, "more than #{@room} buffers on the stack" if @slots == @room

        @slot[n.id] = (@slots += 1) - 1
      end

      def dm(n)
        return splat(n.c) if n.op == :const
        home(n) ? load(n) : @val.fetch(n.id)
      end

      # 16 lanes of a value in a vector register
      def x(n, i)
        return splat_x(bits(n.c)) if n.op == :const

        v = reg(:x)
        if (h = home(n))
          op "vldb #{v}, #{addr(h, 64 * i)}", mem: [h[1], h[2] + 64 * i, 64] if h[0] != "sp"
          op "vlda #{v}, #{addr(h, 64 * i)}", mem: [h[1], h[2] + 64 * i, 64] if h[0] == "sp"
        else
          op "vmov #{v}, #{@val.fetch(n.id)[P[i]]}"
        end
        v
      end

      def splat_x(b)
        v = reg(:x)
        op "vbcst.32 #{v}, #{b.zero? ? ZERO : number(b)}"
        v
      end

      def splat(c)
        v = reg(:dm)
        return v.tap { op "vclr #{v}" } if c.zero?
        s = splat_x(bits(c))
        op "vmov #{v[:ll]}, #{s}"
        op "vmov #{v[:lh]}, #{s}"
        op "vmov #{v[:h]}, #{v[:l]}"
        v
      end

      def join(parts)
        v = reg(:dm)
        parts.each_with_index { |s, i| op "vmov #{v[P[i]]}, #{s}" }
        v
      end

      # a value as the sum of two bf16; the low one is nil if it is 0
      def split(n)
        if n.op == :const
          h = XdnaMap.bf16(n.c)
          l = XdnaMap.bf16(XdnaMap.f32(XdnaMap.f32(n.c) - h))
          return [h, l].map do |f|
            next if f.zero?
            v, r = reg(:y), number(bits(f) >> 16)
            op "vbcst.16 #{v[:x0]}, #{r}"
            op "vbcst.16 #{v[:x1]}, #{r}"
            v
          end
        end
        return @half[n.id] if @half[n.id]
        s = dm(n)
        h, l, d = reg(:y), reg(:y), reg(:dm)
        to_bf16(h, s)
        op "vmsc.f #{d}, #{s}, #{h}, #{ONE}, #{FMA}"
        to_bf16(l, d)
        home(n) ? [h, l] : @half[n.id] = [h, l]
      end

      def to_bf16(y, v)
        op "vconv.bf16.fp32 #{y[:x0]}, #{v[:l]}"
        op "vconv.bf16.fp32 #{y[:x1]}, #{v[:h]}"
      end

      # c + a b
      def fma(n)
        p = split(n.args[0])
        q = n.args[0].equal?(n.args[1]) ? p : split(n.args[1])
        acc = splat(n.c)
        [[p[0], q[0]], [p[0], q[1]], [p[1], q[0]]].each do |s, t|
          next unless s && t
          v = reg(:dm)
          op "vmac.f #{v}, #{acc}, #{s}, #{t}, #{FMA}"
          acc = v
        end
        acc
      end

      def add(x, y, minus: false)
        v = reg(:dm)
        op "#{minus ? "vsub" : "vadd"}.f #{v}, #{x}, #{y}, #{ADD}"
        v
      end

      # for 32 lanes at a time, a mask of the ones where v < 0 (test "vlt") or v >= 0 ("vge"): [bits of 0-15, of 16-31] each
      def masks(v, test)
        zero = splat_x(0)
        %i[l h].flat_map do |half|
          s, m, m2 = reg(:x), reg(:r), reg(:r)
          op "vconv.bf16.fp32 #{s}, #{v[half]}"
          op "#{test}.bf16 #{m}, #{s}, #{zero}"
          op "lshl #{m2}, #{m}, #{HALF}"
          [m, m2]
        end
      end

      def choose(mask, yes, no)
        v = reg(:x)
        op "vsel.32 #{v}, #{no}, #{yes}, #{mask}"
        v
      end

      def step(n)
        s, t, = n.args
        v = case n.op
            when :fma then fma(n)
            when :abs
              mask = splat_x(0x7FFFFFFF)
              join(4.times.map { |i| reg(:x).tap { |d| op "vband #{d}, #{x(s, i)}, #{mask}" } })
            when :sum
              case n.c
              when [1, 1] then add(dm(s), dm(t))
              when [1, -1] then add(dm(s), dm(t), minus: true)
              when [-1, 1] then add(dm(t), dm(s), minus: true)
              else add(add(splat(0.0), dm(s), minus: true), dm(t), minus: true)
              end
            when :addc then n.c[0] == 1 ? add(dm(s), splat(n.c[1])) : add(splat(n.c[1]), dm(s), minus: true)
            when :max, :min
              c = splat(n.c)
              m = masks(n.op == :max ? add(dm(s), c, minus: true) : add(c, dm(s), minus: true), "vlt")
              cx = splat_x(bits(n.c))
              join(4.times.map { |i| choose(m[i], cx, x(s, i)) })
            when :round then add(dm(s), splat(MAGIC))
            when :frac then add(dm(s), add(dm(t), splat(MAGIC), minus: true), minus: true)
            when :pow2
              bias = splat_x((127 - MAGIC_BITS) & 0xFFFFFFFF)
              join(4.times.map do |i|
                k, w, o = reg(:x), reg(:dm), reg(:x)
                op "vadd.32 #{k}, #{x(s, i)}, #{bias}"
                op "vups.2x #{w[:l]}, #{k}, #{SHIFT}, upssign1"
                op "vsrs.2x #{o}, #{w[:l]}, #{NOSHIFT}, srssign1"
                o
              end)
            when :rinv then return rinv(n, s)
            when :sel
              m = masks(add(dm(s), splat(0.0), minus: true), "vge") # -0 - 0 is 0: the comparison has -0 below 0
              join(4.times.map { |i| choose(m[i], x(t, i), x(n.args[2], i)) })
            end
        @val[n.id] = v
        keep(n, v) if @keep.include?(n.id)
      end

      def keep(n, v)
        fresh_slot(n)
        h = home(n)
        P.each_with_index { |p, i| op "vst #{v[p]}, #{addr(h, 64 * i)}", mem: [h[1], h[2] + 64 * i, 64] }
      end

      # the core's reciprocal takes one number: from vectors in pairs, back through memory
      def rinv(n, s)
        srcs = 4.times.map { |i| x(s, i) }
        fresh_slot(n)
        h = home(n)
        64.times.each_slice(2) do |i, _|
          l = reg(:l)
          op "vextract.64 #{l}, #{srcs[i / 16]}, ##{i % 16 / 2}, vaddsign1"
          %i[lo hi].each_with_index do |part, j|
            r = reg(:r)
            op "inv #{r}, #{l[part]}"
            op "st #{r}, #{addr(h, 4 * (i + j))}", mem: [h[1], h[2] + 4 * (i + j), 4]
          end
        end
      end

      def store
        n = @out[1]
        v = @out[0] == 1 ? dm(n) : add(splat(0.0), dm(n), minus: true)
        # the output lies over the inputs that are read already: one memory with a
        %i[l h].each_with_index { |half, i| op "vst.conv.bf16.fp32 #{v[half]}, [p2, ##{64 * i}]", mem: [:a, 0, 256] }
      end
    end

    module_function

    def setup
      r = XdnaSched::Region.new(r: 1..7) # r0 is the number of blocks
      [[FMA, 0x33C], [ADD, 0x3C], [ZERO, 0], [HALF, -16]].each { |n, v| r.op "mova #{n}, ##{v}", "movx #{n}, ##{v}", "mov #{n}, ##{v}" }
      one = r.reg(:r)
      r.op "movxm #{one}, ##{0x3F80}"
      %w[x10 x11].each { |x| r.op "vbcst.16 #{x}, #{one}" }
      r.op "mov #{SHIFT}, #23"
      r.op "mov #{NOSHIFT}, #0"
      r.op "mov crrnd, #12" # nearest, ties to even
      r.op "mov crupsmode, #1"
      r.op "mov crsrsmode, #1"
      r
    end

    # keep: nodes whose values go to memory; more of them until the registers suffice
    def compile(expr, tries: 60)
      out = XdnaMap::Builder.new.build(expr)
      raise XdnaMap::Error, "#{expr.inspect} is a constant" if out[1].op == :const
      # IRON adds up the stack of compiled functions only: stay in what the planner gives the C++ kernel
      room = [XdnaMap.compile(expr).buffers, XdnaMap::FREE_BUFFERS].max
      keep = []
      loop do
        body = Body.new(out, keep, room)
        begin
          return [body, body.region.schedule(tries: tries)]
        rescue XdnaSched::Error
          far = body.nodes.reject { |n| %i[a b const round rinv].include?(n.op) || keep.include?(n.id) || n.equal?(out[1]) }
          n = far.max_by { |m| span(body, m) } or raise
          keep += [n.id]
        end
      end
    end

    # steps from a node to its last use
    def span(body, n)
      o = body.order
      o.rindex { |m| m.args.include?(n) } - o.index(n)
    end

    SIZES = [2, 4, 6, 8, 10, 12, 14, 16].freeze
    NOPS = { "lda" => "nopa", "ldb" => "nopb", "alu" => "nopx", "mv" => "nopm", "st" => "nops", "vec" => "nopv", "lng" => "nopxm" }.freeze
    ORDER = %w[lda ldb st alu lng mv vec nop].freeze

    # one word of at least size bytes as [size, operations]; nil if no format has exactly that size
    def word(ops, size)
      by = ops.to_h { |o| [XdnaIsa.op(o).slot, o] }
      return [2, ["nop"]] if ops.empty? && size == 2
      f = XdnaIsa::FORMATS.find { |_, s, fs| s == size && (by.keys - fs).empty? && fs != ["nop"] } or return
      [size, f[2].sort_by { |s| ORDER.index(s) }.map { |s| by[s] || NOPS[s] }]
    end

    # Words as small as they go; the last ones before each stop (an index that must start on 16 bytes) are widened
    def layout(words, stops)
      out = words.map { |w| SIZES.lazy.filter_map { |s| word(w, s) }.first or raise XdnaSched::Error, "no word for #{w}" }
      from = 0
      stops.each do |stop|
        lack = -out[from...stop].sum(&:first) % 16
        (stop - 1).downto(from) do |i|
          break if lack.zero?
          s = SIZES.reverse.find { |c| c > out[i][0] && c - out[i][0] <= lack && word(words[i], c) } or next
          lack -= s - out[i][0]
          out[i] = word(words[i], s)
        end
        raise XdnaSched::Error, "cannot align word #{stop}" unless lack.zero?
        from = stop
      end
      out
    end

    # xdna_map.rb's header with scheduled kernels; what cannot be scheduled stays C++
    def source(exprs, tries: 60)
      parts = exprs.each_with_index.map do |e, i|
        name = "smap#{i}"
        k = kernel(e, name, tries: tries)
        "// #{e}: #{k.body.length + k.pad} cycles for 64 values\nasm(R\"ASM(\n#{k.text})ASM\");\n" \
          "void #{name}(const float *a, const float *b, bfloat16 *d, int32_t blocks);\n" \
          "static inline void map#{i}(const float *s, bfloat16 *d) { #{name}(s, s + GSZ, d, NT / 4); }"
      rescue XdnaSched::Error => err
        "// not scheduled: #{err.message}\n// #{e}\n#{XdnaMap.emit(XdnaMap.compile(e), "map#{i}")}"
      end
      "// generated by scripts/uopgen/targets/xdna_map_asm.rb\n#{parts.join("\n")}\n#{XdnaMap.calls(exprs.size)}\n"
    end

    def kernel(expr, name, tries: 60)
      body, sched = compile(expr, tries: tries)
      frame = body.slots * 256
      bw = sched.words
      # the fewest empty cycles between two rounds with which the replay is still right
      pad = (0..16).find { |p| sched.check(copies: 3, pad: p, still: [:stack]).empty? } or raise XdnaSched::Error, "#{name}: the loop does not close"
      raise XdnaSched::Error, "#{name}: #{sched.check.first}" unless sched.check.empty?
      bw += [[]] * pad
      st = setup.schedule(tries: 8)
      raise XdnaSched::Error, st.check.first unless st.check.empty?
      head = st.words
      head << ["paddxm [sp], ##{frame}"] if frame.positive?
      head += [["add.nc lc, r0, #0"], ["movxm ls, #.L#{name}_body"], ["movxm le, #.L#{name}_last"]] + [[]] * [st.drain, 7].max
      ret = [["ret lr"], frame.positive? ? ["paddxm [sp], #-#{frame}"] : [], [], [], [], []]
      tail = [[]] * [sched.drain - pad, 0].max + ret
      # labels are not numbers: the model reads them as 0
      all = (head + bw + tail).map { |w| w.map { |o| o.gsub(/\[sp, #-(\d+)\]/) { "[sp, #-#{$1.to_i - Body::FRAME_MAX + frame}]" } } }
      plain = all.map { |w| w.map { |o| o.sub(/#\.L\w+/, "#0") } }
      first, last = head.size, head.size + bw.size - 1
      plain[last + 1] = [] if last + 1 >= plain.size
      laid = layout(plain, [first, last])
      laid[last] = word(plain[last], 16)
      sizes = laid.map(&:first)
      laid[-1] = word([], 2 + (-sizes.sum % 16)) || word([], 2) unless (sizes.sum % 16).zero?
      gap = laid[(head.size - 7 - [st.drain - 7, 0].max - 1)...last].sum(&:first)
      raise XdnaSched::Error, "#{name}: the loop ends #{gap} bytes after its setup" if gap < 112
      text = ["\t.text", "\t.globl #{name}", "\t.p2align 4", "\t.type #{name},@function", "#{name}:"]
      laid.each_with_index do |(_, ops), i|
        text << ".L#{name}_body:" if i == first
        text << ".L#{name}_last:" if i == last
        ops = ops.map { |o| o.start_with?("movxm l") ? all[i].find { |q| q.start_with?(o[/\A\S+ \w+/]) } : o }
        text << "\t#{ops.join(" ; ")}"
      end
      text << "\t.size #{name}, .-#{name}"
      Kernel.new(name, st, sched, ret, pad, frame, laid, "#{text.join("\n")}\n")
    end
  end
end
