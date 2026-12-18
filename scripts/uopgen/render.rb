# The C renderer of nfcuop (render_c, render_hexagon in lib/uop/nfcuop_cgen.cpp) in Ruby, for the static programs.
#
# With no options it writes what the library writes, line for line but for the first line, a comment (script_runs in
# tests/uop/test_hexagon.cpp checks that), so it is a place to try code-generation changes without rebuilding the library: edit this
# file and rerun. The options are the experiments:
#
#   tile    Hexagon: a vector reduction (a matmul) computes `tile` rows of its output at once, one vector accumulator per row, so the
#           loads of the operand the rows share are read once for all of them (register tiling, unroll-and-jam of the row loop). 1: none.
#   vector  Hexagon: false keeps every loop nest scalar.
#
# Every program computes what the interpreter computes, bit for bit (docs/notes/uop.md, "C rendering"; docs/notes/uop-kernel-script.md).
require_relative "graph"
require_relative "targets/hvx"
require_relative "mlgo"
require_relative "hexagon_schedule"

module UopGen
  K_ALIGN = 16
  K_LANES = 32

  CTYPE = { "bool" => "uint8_t", "int8" => "int8_t", "int32" => "int32_t", "int64" => "int64_t", "float32" => "float", "float64" => "double" }.freeze
  SFX = { "bool" => "u8", "int8" => "i8", "int32" => "i32", "int64" => "i64", "float32" => "f32", "float64" => "f64" }.freeze
  BYTES = { "bool" => 1, "int8" => 1, "int32" => 4, "int64" => 8, "float32" => 4, "float64" => 8 }.freeze
  LIBM = { "SQRT" => "sqrt", "EXP2" => "exp2", "LOG2" => "log2", "SIN" => "sin", "ACOS" => "acos", "ACOSH" => "acosh",
           "ASIN" => "asin", "ASINH" => "asinh", "ATAN" => "atan", "ATANH" => "atanh", "COSH" => "cosh", "SINH" => "sinh",
           "TAN" => "tan", "EXPM1" => "expm1", "LOG1P" => "log1p", "LOG10" => "log10", "ROUND" => "nearbyint" }.freeze
  BITOP = { "AND" => "&", "OR" => "|", "XOR" => "^" }.freeze

  class RenderError < StandardError; end
  class NoVector < StandardError; end

  module_function

  def float?(dt) = dt == "float32" || dt == "float64"

  def utype(dt) = dt == "int64" ? "uint64_t" : "uint32_t"

  # C's printf("%a", v) for a finite double, as glibc writes it: 0x1.8p+1, 0x0p+0, 0x0.0000000000001p-1022.
  def hexfloat(v)
    bits = [v].pack("G").unpack1("Q>")
    sign = bits >> 63 == 1 ? "-" : ""
    exp = (bits >> 52) & 0x7ff
    mant = bits & ((1 << 52) - 1)
    return "#{sign}0x0p+0" if exp.zero? && mant.zero?
    lead, e = exp.zero? ? [0, -1022] : [1, exp - 1023]
    frac = format("%013x", mant).sub(/0+\z/, "")
    "#{sign}0x#{lead}#{frac.empty? ? "" : "." + frac}p#{e.negative? ? "-" : "+"}#{e.abs}"
  end

  def lit(dt, v)
    case dt
    when "bool" then v != 0 ? "((uint8_t)1)" : "((uint8_t)0)"
    when "int8" then "((int8_t)#{v})"
    when "int32" then v == -2**31 ? "(-2147483647 - 1)" : "((int32_t)#{v})"
    when "int64" then v == -2**63 ? "(-9223372036854775807LL - 1)" : "((int64_t)#{v}LL)"
    else
      t = dt == "float32" ? "float" : "double"
      v = v.to_f
      return "((#{t})NAN)" if v.nan?
      return "((#{t})#{v.negative? ? "-INFINITY" : "INFINITY"})" if v.infinite?
      "((#{t})#{hexfloat(v)})"
    end
  end

  def zero(dt) = lit(dt, float?(dt) ? 0.0 : 0)

  def atomic(e) = !e.empty? && e.match?(/\A\w+\z/)

  def strides(dims)
    st = Array.new(dims.size, 1)
    (dims.size - 1).downto(1) { |k| st[k - 1] = st[k] * dims[k] }
    st
  end

  def flat(idx, dims)
    st = strides(dims)
    out = []
    dims.each_with_index do |d, k|
      next if d == 1 || idx[k] == "0"
      out << (st[k] == 1 ? idx[k] : "(#{idx[k]}) * #{st[k]}")
    end
    out.empty? ? "0" : out.join(" + ")
  end

  def alu2(op, dt, a, b)
    t = CTYPE[dt]
    case op
    when "ADD", "SUB", "MUL"
      sym = { "ADD" => "+", "SUB" => "-", "MUL" => "*" }[op]
      return "((#{t})(#{a} #{sym} #{b}))" if float?(dt)
      u = utype(dt)
      "((#{t})((#{u})(#{a}) #{sym} (#{u})(#{b})))"
    when "MAX" then "nfc_max_#{SFX[dt]}(#{a}, #{b})"
    when "FDIV" then "((#{t})(#{a} / #{b}))"
    when "IDIV", "MOD", "SHL", "SHR" then "nfc_#{op.downcase}_#{SFX[dt]}(#{a}, #{b})"
    when "ATAN2" then "((#{t})atan2((double)(#{a}), (double)(#{b})))"
    when "AND", "OR", "XOR" then "((#{t})((#{a}) #{BITOP[op]} (#{b})))"
    else raise RenderError, "render_c: no C for #{op}"
    end
  end

  # nfcuop_arena.cpp: largest first (ties by name), into the smallest gap among the placed buffers whose intervals overlap it, else after
  # them. tensors: [name, size, start, end]. Returns [offsets by name, arena bytes].
  def plan_arena(tensors, align)
    ts = tensors.map { |n, size, s, e| [(size + align - 1) / align * align, n, s, e] }.sort_by { |size, n, _, _| [-size, n] }
    placed = []
    offsets = {}
    arena = 0
    ts.each do |size, name, start, fin|
      blocking = placed.reject { |s, e, _, _| fin < s || e < start }.map { |_, _, lo, hi| [lo, hi] }.sort
      best = best_gap = -1
      cursor = 0
      blocking.each do |lo, hi|
        gap = lo - cursor
        best, best_gap = cursor, gap if gap >= size && (best_gap.negative? || gap < best_gap)
        cursor = [cursor, hi].max
      end
      best = cursor if best.negative?
      offsets[name] = best
      placed << [start, fin, best, best + size]
      arena = [arena, best + size].max
    end
    [offsets, arena]
  end

  # The statements a loop body needs before its store (index temporaries).
  class KGen
    attr_reader :stmts

    def initialize(ix)
      @stmts = []
      @tmp = 0
      @ix = ix
    end

    def bind(e)
      return e if UopGen.atomic(e)
      n = "t#{@tmp}"
      @tmp += 1
      @stmts << "const #{@ix} #{n} = #{e};"
      n
    end
  end

  class Renderer
    attr_reader :source, :kernels, :vector_kernels, :tiled_kernels, :kernel_names, :temporaries, :arena_bytes

    def initialize(graph, target: "host", tile: 1, vector: true, prefetch: false, dma: false, udma: false, vtcm: nil,
                   auto: false, vtcm_chunk: STAGE_CHUNK, fusion: MLGO::Materialize, canon_nan: nil, schedule: nil)
      @g = graph
      # --fusion-policy (mlgo.rb): decides, for a node with several uses, whether it is stored or recomputed in each consumer
      raise RenderError, "the fusion policy applies to the host target only" if fusion != MLGO::Materialize && target != "host"
      @fusion = fusion
      # schedule (hexagon_schedule.rb): a policy that picks, for each kernel that can run in vectors, tile / l2fetch / copies / scalar
      raise RenderError, "the schedule policy applies to the hexagon target only" if schedule && target != "hexagon"
      @schedule = schedule
      @sched_dma = false
      # canon_nan: every float operation returns the one NaN 0x7fc00000 for a NaN, so the bits of a NaN do not depend on which operand
      # the compiler adds first or on whether an expression is computed once and stored or again in each consumer; on by default with
      # a fusion policy other than the default, which recomputes expressions (docs/notes/uop-mlgo.md)
      @canon = canon_nan.nil? ? fusion != MLGO::Materialize : canon_nan
      raise RenderError, "canonical NaNs apply to the host target only" if @canon && target != "host"
      # --auto: per kernel, the copies (--overlap=dma) for a reduction, l2fetch (--prefetch) for the rest; operands staged as --vtcm
      @auto = auto && target == "hexagon"
      vtcm ||= STAGE_MIN if @auto
      @prefetch = (prefetch || @auto) && target == "hexagon"
      @vtcm_min = target == "hexagon" ? vtcm : nil   # --vtcm[=MIN]: stage invariant vector operands of at least MIN bytes in VTCM
      @dma = (dma || udma || @vtcm_min) && target == "hexagon"
      @vtcm_chunk = vtcm_chunk   # --vtcm-chunk: the bytes of rows per chunk of a reduction's staged operands
      @udma = udma   # --dma=udma: nfc_dma_start / nfc_dma_wait on the user DMA engine (HVX.udma), not the copy shim
      @remap = nil
      @aligned = nil
      @aligned_used = false
      @dma_bufs = []
      @l2fetch_used = false
      @stage = nil
      @chunk = nil
      @vtcm_need = 0     # the most VTCM bytes one kernel stages
      @stage_max = 0     # the most copies one kernel stages (user DMA ring slots)
      @loads = nil
      @hex = target == "hexagon"
      @ix = @hex ? "int32_t" : "int64_t"
      @tile = [1, tile].max
      @vector = vector
      @real = {}.compare_by_identity
      @buf = {}.compare_by_identity
      @in_index = graph.inputs.each_with_index.to_h
      @body = +""
      @kernels = @vector_kernels = @tiled_kernels = 0
      @kernel_names = []
      @cur = 0
      @defs = {}.compare_by_identity
      @last_read = {}.compare_by_identity
      @packs = []
      @vrmpy_used = false
    end

    # ---- scalar expressions ----

    def kgen = KGen.new(@ix)

    def elem(n, idx, g)
      if @real[n]
        @last_read[n] = @cur
        return "#{@buf[n]}[#{UopGen.flat(idx, n.shape)}]"
      end
      elem_op(n, idx, g)
    end

    # The index of n's source at index idx of n, and for PAD the condition that it is inside the source.
    def src_index(n, idx, g)
      src = n.src[0]
      r = src.shape.size
      s = Array.new(r, "0")
      cond = ""
      case n.op
      when "RESHAPE"
        a = n.shape.each_with_index.select { |d, _| d > 1 }
        b = src.shape.each_with_index.select { |d, _| d > 1 }
        if a.size == b.size && a.zip(b).all? { |x, y| x[0] == y[0] }
          a.zip(b) { |x, y| s[y[1]] = idx[x[1]] }
        else
          # the dimensions match in groups of equal products ([2, 6, 2048, 2048] and [2, 12288, 2048]: 2 | 6 2048 | 2048): only
          # a group that merges or splits computes an index, from its own indices (render_c's Reshape, nfcuop_cgen.cpp)
          i = j = 0
          while i < a.size || j < b.size
            i0, j0 = i, j
            pa = pb = 1
            loop do
              if pa <= pb && i < a.size then pa *= a[i][0]; i += 1
              elsif j < b.size then pb *= b[j][0]; j += 1
              else break
              end
              break if pa == pb
            end
            f = ""
            st = 1
            (i - 1).downto(i0) do |k|
              t = st == 1 ? idx[a[k][1]] : "(#{idx[a[k][1]]}) * #{st}"
              f = f.empty? ? t : "#{t} + #{f}"
              st *= a[k][0]
            end
            f = g.bind(f) if i - i0 > 1
            st = 1
            (j - 1).downto(j0) do |k|
              e = st == 1 ? f : "(#{f} / #{st})"
              e = "(#{e} % #{b[k][0]})" if k > j0
              s[b[k][1]] = j - j0 > 1 ? g.bind(e) : e
              st *= b[k][0]
            end
          end
        end
      when "PERMUTE"
        r.times { |k| s[n.arg[k]] = idx[k] }
      when "EXPAND"
        r.times { |k| s[k] = src.shape[k] == 1 ? "0" : idx[k] }
      when "SHRINK"
        r.times { |k| s[k] = n.arg[k].zero? ? idx[k] : g.bind("(#{idx[k]} + #{n.arg[k]})") }
      when "FLIP"
        s = idx.dup
        n.arg.each do |ax|
          d = src.shape[ax]
          s[ax] = g.bind("(#{d - 1} - #{idx[ax]})") if d > 1
        end
      when "PAD"
        conds = []
        r.times do |k|
          before, after = n.arg[k], n.arg[r + k]
          if before.zero? && after.zero?
            s[k] = idx[k]
            next
          end
          conds << "(#{idx[k]} >= #{before} && #{idx[k]} < #{before + src.shape[k]})"
          s[k] = before.zero? ? idx[k] : g.bind("(#{idx[k]} - #{before})")
        end
        cond = conds.join(" && ")
      end
      [s, cond]
    end

    def cast(n, a)
      to = n.dtype
      from = n.src[0].dtype
      t = CTYPE[to]
      return a if to == from
      return "((uint8_t)((#{a}) != 0))" if to == "bool"
      if UopGen.float?(from)
        return "nfc_f2i32((double)(#{a}))" if to == "int32"
        return "nfc_f2i64((double)(#{a}))" if to == "int64"
        return "nfc_f2i8((double)(#{a}))" if to == "int8"
        return "((#{t})(#{a}))"
      end
      return "nfc_wrap32(#{a})" if to == "int32" && from == "int64"
      return "nfc_wrap8(#{a})" if to == "int8" && from != "bool"
      "((#{t})(#{a}))"
    end

    CNAN_OPS = %w[CONST VAR WHERE].freeze

    def elem_op(n, idx, g)
      e = elem_op0(n, idx, g)
      return e unless @canon && UopGen.float?(n.dtype) && !CNAN_OPS.include?(n.op) && !MOVEMENT.include?(n.op)
      "nfc_cnan_#{SFX[n.dtype]}(#{e})"
    end

    def elem_op0(n, idx, g)
      dt = n.dtype
      op = n.op
      t = CTYPE[dt]
      return UopGen.lit(dt, n.value) if op == "CONST"
      return "in_#{@in_index.fetch(n.name)}[#{UopGen.flat(idx, n.shape)}]" if op == "VAR"
      if MOVEMENT.include?(op)
        s, cond = src_index(n, idx, g)
        v = elem(n.src[0], s, g)
        return op == "PAD" ? "((#{cond}) ? #{v} : #{UopGen.zero(dt)})" : v
      end
      raise RenderError, "render_c: a reduction must be materialized" if REDUCE.include?(op)
      sub = ->(k) { elem(n.src[k], idx, g) }   # the operands are rendered in order: the index temporaries are numbered that way
      case op
      when "NEG"
        return "((#{t})(-#{sub[0]}))" if UopGen.float?(dt)
        u = UopGen.utype(dt)
        "((#{t})((#{u})0 - (#{u})(#{sub[0]})))"
      when *LIBM.keys
        return "((#{t})nfc_sqrt((double)(#{sub[0]})))" if @hex && op == "SQRT"
        raise RenderError, "render_hexagon: #{op} needs libm, which a freestanding Hexagon program does not have" if @hex
        "((#{t})#{LIBM[op]}((double)(#{sub[0]})))"
      when "CMPLT", "CMPNE"
        a = sub[0]
        b = sub[1]
        "((uint8_t)((#{a}) #{op == "CMPLT" ? "<" : "!="} (#{b})))"
      when "WHERE"
        c = sub[0]
        a = sub[1]
        b = sub[2]
        "((#{c}) ? (#{a}) : (#{b}))"
      when "CAST" then cast(n, sub[0])
      else
        raise RenderError, "render_hexagon: Atan2 needs libm, which a freestanding Hexagon program does not have" if @hex && op == "ATAN2"
        a = sub[0]
        b = sub[1]
        UopGen.alu2(op, n.src[0].dtype, a, b)
      end
    end

    # ---- Hexagon vectors (lib/uop/nfcuop_cgen.cpp, "Hexagon vectors") ----
    #
    # `coef` says, for each dimension of the node being rendered, whether its index advances with the lane (1) or not (0). A load
    # whose flat offset advances one element per lane is a vector load; one that does not move is a splat; anything else is NoVector.

    def src_coef(n, coef)
      src = n.src[0]
      r = src.shape.size
      c = Array.new(r, 0)
      return c if coef.none?(&:positive?)
      case n.op
      when "RESHAPE"
        a = n.shape.each_with_index.select { |d, _| d > 1 }
        b = src.shape.each_with_index.select { |d, _| d > 1 }
        if a.size == b.size && a.zip(b).all? { |x, y| x[0] == y[0] }
          a.zip(b) { |x, y| c[y[1]] = coef[x[1]] }
          return c
        end
        last = n.shape.size - 1
        raise NoVector if (0...last).any? { |k| coef[k].positive? } || r.zero? || src.shape[r - 1] != n.shape[last]
        c[r - 1] = 1
        c
      when "PERMUTE"
        r.times { |k| c[n.arg[k]] = coef[k] }
        c
      when "EXPAND" then (0...r).map { |k| src.shape[k] == 1 ? 0 : coef[k] }
      when "SHRINK" then coef.dup
      when "FLIP"
        raise NoVector if n.arg.any? { |ax| coef[ax].positive? && src.shape[ax] > 1 }
        coef.dup
      when "PAD"
        raise NoVector if (0...r).any? { |k| (n.arg[k] != 0 || n.arg[r + k] != 0) && coef[k].positive? }
        coef.dup
      else raise NoVector
      end
    end

    # A load at `at` of a buffer of `shape`: a vector load (one element per lane) or a splat (the same element in every lane).
    def vload(buf, at, shape, coef, g, elem)
      st = UopGen.strides(shape)
      step = (0...shape.size).sum { |k| coef[k].positive? && shape[k] != 1 ? st[k] : 0 }
      raise NoVector unless step.zero? || step == 1
      @loads << [buf, at, g, step == 1 ? K_LANES : 1, UopGen.numel(shape), elem] if @loads
      ld = step == 1 && @aligned&.include?([buf, at]) ? "nfc_vlda" : "nfc_vld"   # --overlap=dma: an address proved 128-byte aligned
      if (d = @remap && @remap[buf])   # --overlap=dma: this iteration's copy of the buffer
        at = "(#{at}) - (#{d[:lo0]} + #{d[:outer]} * #{d[:d]})"
        buf = d[:cur]
      elsif step == 1 && (sg = @stage && @stage[buf])   # --vtcm: the kernel's copy in VTCM (vector loads only; a splat reads the buffer)
        if sg[:kc] then at = "(#{at}) - #{sg[:kb]}"   # this chunk's copy, or the buffer itself (nfc_kb 0) without VTCM
        elsif sg[:lo].positive? then at = "(#{at}) - #{sg[:lo]}"
        end
        buf = sg[:cur]
      end
      @aligned_used ||= ld == "nfc_vlda"
      step == 1 ? "#{ld}(&#{buf}[#{at}])" : "nfc_vsplat(#{buf}[#{at}])"
    end

    # The store of vector v at `at` of buffer out: aligned (--overlap=dma) when the index is a multiple of 32 for every value of the
    # loop variables, out starting 128-byte aligned (aligned_loads).
    def vstore(out, at, v)
      st = @aligned && residue(at, kgen, @aligned_vars)&.zero? ? "nfc_vsta" : "nfc_vst"
      @aligned_used ||= st == "nfc_vsta"
      "#{st}(&#{out}[#{at}], #{v});"
    end

    # [C expression, mask?] of n's 32 lanes at idx.
    def vexpr(n, idx, coef, g)
      return vexpr_op(n, idx, coef, g) unless @real[n]
      raise NoVector unless n.dtype == "int32"
      v = vload(@buf[n], UopGen.flat(idx, n.shape), n.shape, coef, g, BYTES[n.dtype])
      @last_read[n] = @cur
      [v, false]
    end

    def vexpr_op(n, idx, coef, g)
      dt = n.dtype
      op = n.op
      if op == "CONST"
        return ["nfc_vsplat(#{UopGen.lit(dt, n.value)})", false] if dt == "int32"
        return [n.value != 0 ? "nfc_vsplat(-1)" : "nfc_vsplat(0)", true] if dt == "bool"
        raise NoVector
      end
      if op == "VAR"
        raise NoVector unless dt == "int32"
        return [vload("in_#{@in_index.fetch(n.name)}", UopGen.flat(idx, n.shape), n.shape, coef, g, BYTES[dt]), false]
      end
      if MOVEMENT.include?(op)
        sc = src_coef(n, coef)
        s, cond = src_index(n, idx, g)
        e, m = vexpr(n.src[0], s, sc, g)
        e = "((#{cond}) ? #{e} : nfc_vsplat(0))" if op == "PAD"   # the condition does not change along the lanes
        return [e, m]
      end
      raise NoVector if REDUCE.include?(op)
      f = HVX.form(op, dt, n.src.map(&:dtype)) or raise NoVector
      args = f.ins.each_with_index.map do |sdt, k|   # in order: the index temporaries are numbered that way
        e, m = vexpr(n.src[k], idx, coef, g)
        raise NoVector unless m == (sdt == "bool")
        e
      end
      [HVX.render(f, args), dt == "bool"]
    end

    # ---- loop nests ----

    # The index of a reduction's source at idx: each reduced axis is its loop variable r<axis>, or 0 where the source has size 1.
    def reduce_index(n, idx, ds)
      sidx = idx.dup
      loops = []
      n.arg.each do |a|
        one = ds[a] <= 1
        sidx[a] = one ? "0" : "r#{a}"
        loops << a unless one
      end
      [sidx, loops]
    end

    def pad(d) = "  " * d

    def emit(d, line) = @body << pad(d) << line << "\n"

    # The code of one element of n at idx (inside the loops of its kernel).
    def point(n, out, idx, depth)
      store = "#{out}[#{UopGen.flat(idx, n.shape)}]"
      unless REDUCE.include?(n.op)
        g = kgen
        v = elem_op(n, idx, g)
        g.stmts.each { |s| emit(depth, s) }
        emit(depth, "#{store} = #{v};")
        return
      end
      src = n.src[0]
      t = CTYPE[n.dtype]
      sidx, loops = reduce_index(n, idx, src.shape)
      g = kgen
      v = elem(src, sidx, g)
      emit(depth, "{ #{t} acc = 0; int first = 1;")
      d2 = depth + 1
      loops.each do |ax|
        emit(d2, "for (#{@ix} r#{ax} = 0; r#{ax} < #{src.shape[ax]}; r#{ax}++) {")
        d2 += 1
      end
      g.stmts.each { |s| emit(d2, s) }
      emit(d2, "#{t} v = #{v};")
      step = UopGen.alu2(n.op == "REDUCE_SUM" ? "ADD" : "MAX", n.dtype, "acc", "v")
      step = "nfc_cnan_#{SFX[n.dtype]}(#{step})" if @canon && UopGen.float?(n.dtype)
      emit(d2, "if (first) { acc = v; first = 0; } else acc = #{step};")
      loops.each do
        d2 -= 1
        emit(d2, "}")
      end
      emit(depth, "#{store} = acc; }")
    end

    def lane_coef(n) = Array.new(n.shape.size, 0).tap { |c| c[-1] = 1 }

    # The vector loop body at vidx (the lane dimension's index is "j"): [depth, line] pairs, or NoVector.
    def vector_body(n, out, vidx, depth)
      g = kgen
      unless REDUCE.include?(n.op)
        e, m = vexpr_op(n, vidx, lane_coef(n), g)
        raise NoVector if m
        return g.stmts.map { |s| [depth, s] } + [[depth, vstore(out, UopGen.flat(vidx, n.shape), e)]]
      end
      sidx, loops = reduce_index(n, vidx, n.src[0].shape)
      e, m = vexpr(n.src[0], sidx, lane_coef(n), g)
      raise NoVector if m
      vreduce(n, out, [vidx], [e], g, loops, depth)
    end

    # A vector reduction with one accumulator per output index of vidxs. Int32 sums wrap and maxima do not depend on the order, so
    # starting from 0 (or INT32_MIN) and accumulating lane-wise is the interpreter's value bit for bit.
    def vreduce(n, out, vidxs, exprs, g, loops, depth)
      ds = n.src[0].shape
      start = n.op == "REDUCE_SUM" ? "0" : "INT32_MIN"
      f = n.op == "REDUCE_SUM" ? "nfc_vadd" : "nfc_vmax"
      acc = exprs.size == 1 ? ["vacc"] : (0...exprs.size).map { |t| "vacc#{t}" }
      # --vtcm chunks: the reduction over chunk [nfc_k0, nfc_k1) of its chunked axis, from the sums of the chunks before it
      ck = @chunk && loops.any? { |ax| "r#{ax}" == @chunk[:ax] }
      lines = acc.zip(vidxs).map do |a, v|
        init = ck ? "nfc_k0 ? nfc_vld(&#{out}[#{UopGen.flat(v, n.shape)}]) : nfc_vsplat(#{start})" : "nfc_vsplat(#{start})"
        [depth, "nfc_vi32 #{a} = #{init};"]
      end
      d2 = depth
      loops.each do |ax|
        lo, hi = ck && "r#{ax}" == @chunk[:ax] ? %w[nfc_k0 nfc_k1] : [0, ds[ax]]
        lines << [d2, "for (#{@ix} r#{ax} = #{lo}; r#{ax} < #{hi}; r#{ax}++) {"]
        d2 += 1
      end
      lines.concat(g.stmts.map { |s| [d2, s] })
      acc.zip(exprs) { |a, e| lines << [d2, "#{a} = #{f}(#{a}, #{e});"] }
      loops.each do
        d2 -= 1
        lines << [d2, "}"]
      end
      acc.zip(vidxs) { |a, v| lines << [depth, vstore(out, UopGen.flat(v, n.shape), a)] }
      lines
    end

    # Row t of a tile: the index with dimension m at idx[m] + t.
    def tile_row(idx, m, t) = idx.dup.tap { |v| v[m] = "(#{idx[m]} + #{t})" if t.positive? }

    # A vector reduction over @tile rows of dimension m: one accumulator per row, in one reduction loop.
    def tiled_body(n, out, vidx, m, depth)
      g = kgen
      vidxs = []
      exprs = []
      loops = nil
      @tile.times do |t|
        v = tile_row(vidx, m, t)
        sidx, loops = reduce_index(n, v, n.src[0].shape)
        e, mk = vexpr(n.src[0], sidx, lane_coef(n), g)
        raise NoVector if mk
        vidxs << v
        exprs << e
      end
      vreduce(n, out, vidxs, exprs, g, loops, depth)
    end

    # The vector loop over the lane dimension and its scalar tail, at idx.
    def vector_loop(n, out, idx, depth)
      l = n.shape.size - 1
      vidx = idx.dup
      vidx[l] = "j"
      lines = vector_body(n, out, vidx, depth + 1)
      emit(depth, "#{@ix} j = 0;")
      emit(depth, "for (; j + #{K_LANES} <= #{n.shape[l]}; j += #{K_LANES}) {")
      lines.each { |d, s| emit(d, s) }
      emit(depth, "}")
      emit(depth, "for (; j < #{n.shape[l]}#{TAIL_ONCE if @chunk}; j++) {")
      point(n, out, vidx, depth + 1)
      emit(depth, "}")
    end

    # ---- prefetch (l2fetch) ----
    #
    # The vector loads of a kernel, recorded by vload as [buffer, flat index, KGen, lanes, numel, element bytes], are evaluated at the
    # corners of the loop ranges: the range of elements a buffer is read at for one value of the outer loop variable. When that range moves
    # by the same amount each iteration, the next iteration's range is fetched at the top of each one; before the loops, the first.
    # A prefetch is a hint (no value depends on it), so this only has to be a good guess, not exact; it is skipped when it is not affine.

    # A C integer expression of render.rb's index arithmetic (+ - * / %, parentheses, names) at env, with C's truncating division.
    def self.ceval(e, env)
      toks = e.scan(/\d+|[A-Za-z_]\w*|[-+*\/%()]/)
      pos = 0
      peek = -> { toks[pos] }
      take = -> { toks[pos].tap { pos += 1 } }
      prim = nil
      unary = lambda do
        if peek[] == "-" then take[]; -unary[]
        elsif peek[] == "(" then take[]; v = prim[]; take[]; v
        else
          t = take[]
          t.match?(/\A\d+\z/) ? t.to_i : env.fetch(t)
        end
      end
      term = lambda do
        v = unary[]
        while %w[* / %].include?(peek[])
          o = take[]
          w = unary[]
          raise ZeroDivisionError if w.zero? && o != "*"
          v = case o
              when "*" then v * w
              when "/" then (v.abs / w.abs) * (v * w <=> 0)
              else v - (v.abs / w.abs) * (v * w <=> 0) * w
              end
        end
        v
      end
      prim = lambda do
        v = term[]
        v = take[] == "+" ? v + term[] : v - term[] while %w[+ -].include?(peek[])
        v
      end
      prim[]
    end

    # buffer -> [lo, hi, numel, element bytes] of the recorded loads with the variables of `ranges` at every corner and `fixed` set.
    def footprint(loads, ranges, fixed)
      names = ranges.keys
      out = {}
      (0...(1 << names.size)).each do |bits|
        env = fixed.dup
        names.each_with_index { |nm, k| env[nm] = ranges[nm][(bits >> k) & 1] }
        loads.map { |l| l[2] }.uniq.each do |g|
          g.stmts.each do |st|
            nm, e = st.match(/\Aconst \w+ (\w+) = (.*);\z/).captures
            env[nm] = Renderer.ceval(e, env)
          end
        end
        loads.each do |buf, at, _g, lanes, numel, bytes|
          i = Renderer.ceval(at, env)
          lo, hi = out.fetch(buf, [i, i + lanes - 1, numel, bytes])
          out[buf] = [[lo, i].min, [hi, i + lanes - 1].max, numel, bytes]
        end
      end
      out
    end

    # The flat index `at` (after g's temporaries) minus sum sub[v] * v, mod 32, when it is the same for every value of the loop
    # variables `vars` (j only at multiples of 32); else nil. The index arithmetic without / or % is affine, so it is that residue
    # everywhere when its value at 0 and its coefficients (the steps from 0) say so.
    def residue(at, g, vars, sub = {})
      return nil if (g.stmts + [at]).any? { |e| e.match?(%r{[/%?]}) }
      val = lambda do |env|
        g.stmts.each do |st|
          nm, e = st.match(/\Aconst \w+ (\w+) = (.*);\z/).captures
          env[nm] = Renderer.ceval(e, env)
        end
        Renderer.ceval(at, env)
      end
      zero = vars.to_h { |v| [v, 0] }
      v0 = val[zero.dup]
      return nil unless vars.all? do |v|
        step = v == "j" ? K_LANES : 1
        ((val[zero.merge(v => step)] - v0 - sub.fetch(v, 0) * step) % K_LANES).zero?
      end
      v0 % K_LANES
    rescue KeyError
      nil
    end

    # --overlap=dma: [buffer, flat index] of the recorded vector loads at a 128-byte aligned address. A buffer starts 128-byte aligned:
    # an input or an output (Hexagon callers pass them so, as HexagonModule's harness does), an intermediate (the arena is placed at 128
    # bytes with --overlap=dma), a copy (nfc_dma<k>, its halves a multiple of 32 elements); then the index has to be a multiple of 32
    # elements for every value of the loop variables. A copy's index is relative to the copy's start, lo0 + outer * d.
    def aligned_loads(vars, plans)
      ok = @loads.select { |l| l[3] == K_LANES }.group_by { |buf, at| [buf, at] }.select do |(buf, _), ls|
        ls.all? do |_, at, g|
          if (d = plans[buf])
            res = residue(at, g, vars, { d[:outer] => d[:d] })
            res && ((res - d[:lo0]) % K_LANES).zero?
          else
            residue(at, g, vars)&.zero?
          end
        end
      end
      ok.keys
    end

    # [lines before the loops, lines at the top of the outer loop] for a vector kernel.
    def prefetch_lines(n, outer, step, last, ranges, skip)
      loads = @loads.reject { |l| skip.key?(l[0]) }
      return [[], []] if loads.empty?
      fix = ->(v) { outer ? { outer => v } : {} }
      r = ranges.reject { |k, _| k == outer }
      at0 = footprint(loads, r, fix[0])
      pre = at0.map do |buf, (lo, hi, numel, bytes)|
        lo = lo.clamp(0, numel - 1)
        hi = hi.clamp(0, numel - 1)
        "nfc_l2fetch(&#{buf}[#{lo}], #{(hi - lo + 1) * bytes});"
      end
      return [pre, []] unless outer && last >= step
      at1 = footprint(loads, r, fix[step])
      atl = footprint(loads, r, fix[last])
      inner = []
      at0.each do |buf, (lo0, hi0, numel, bytes)|
        lo1, hi1 = at1[buf]
        lol, hil = atl[buf]
        d = lo1 - lo0
        next if d.zero? || hi1 - lo1 != hi0 - lo0 || lo0.negative? || hil >= numel || lol != lo0 + last / step * d
        nxt = step == 1 ? "(#{outer} + 1)" : "(#{outer} + #{step}) / #{step}"
        inner << "if (#{outer} + #{step} <= #{last}) nfc_l2fetch(&#{buf}[#{lo0} + #{nxt} * #{d}], #{(hi0 - lo0 + 1) * bytes});"
      end
      [pre, inner]
    end

    # ---- transfer/compute overlap (--overlap=dma) ----
    #
    # A buffer whose range per outer iteration moves by the same step (the rows of A in a matmul, of p and q in an elementwise
    # kernel) is copied into one of two buffers while the previous iteration computes on the other: start the copy of iteration 0
    # before the loop; at the top of iteration i, wait for it, then start the copy of i + 1, and compute on i's. The vector loads
    # of the buffer read the copy. The copies go through nfc_dma_start / nfc_dma_wait (targets/hvx.rb): a memcpy at the start here,
    # so the schedule is checked bit for bit on the host and under qemu; on a device they would be the user DMA engine into VTCM.
    # Only affine index arithmetic (no / or %), and at most DMA_MAX bytes per copy.
    #
    # Alignment: a copy starts `s` elements before the iteration's range, s < 32, chosen so that as many of the buffer's vector loads
    # as possible land on a multiple of 32 elements (128 bytes) in the copy, whose halves are 128-byte aligned: s = 0 when the loads
    # are aligned relative to the range's start (the rows of p and q in an elementwise kernel), or the range's start mod 32 when they are
    # aligned in the buffer itself (the copy then starts at an aligned address of the source). Those loads, and the loads of the other
    # buffers at an index proved a multiple of 32, are aligned loads (nfc_vlda; `aligned_loads`).
    DMA_MAX = 65_536

    def dma_plan(outer, last, ranges)
      return {} if @loads.empty? || last < 1
      r = ranges.reject { |k, _| k == outer }
      at0 = footprint(@loads, r, { outer => 0 })
      at1 = footprint(@loads, r, { outer => 1 })
      atl = footprint(@loads, r, { outer => last })
      plans = {}
      at0.each do |buf, (lo0, hi0, numel, bytes)|
        next if @loads.any? { |b, at, g| b == buf && (g.stmts + [at]).any? { |e| e.match?(%r{[/%]}) } }
        lo1, hi1 = at1[buf]
        lol, hil = atl[buf]
        d = lo1 - lo0
        f = hi0 - lo0 + 1
        next if d.zero? || hi1 - lo1 != f - 1 || lo0.negative? || hil >= numel || lol != lo0 + last * d || f * bytes > DMA_MAX
        # the shift that aligns the most vector loads in the copy (ties: the smallest), if the copy stays inside the buffer
        votes = Hash.new(0)
        @loads.each do |b, at, g, lanes|
          next unless b == buf && lanes == K_LANES
          res = residue(at, g, ranges.keys, { outer => d })
          votes[(lo0 - res) % K_LANES] += 1 if res
        end
        s = votes.max_by { |sh, n| [n, -sh] }&.first || 0
        s = 0 if s > [lo0, lol].min || (f + s) * bytes > DMA_MAX
        lo0 -= s
        f += s
        k = @dma_bufs.size
        @dma_bufs << "static int32_t nfc_dma#{k}[#{2 * ((f + 31) / 32 * 32)}] __attribute__((aligned(128)));\n"
        plans[buf] = { lo0: lo0, d: d, half: (f + 31) / 32 * 32, bytes: f * bytes, outer: outer, last: last, buf: "nfc_dma#{k}", cur: "nfc_cur#{k}" }
      end
      plans
    end

    # ---- operands staged in VTCM (--vtcm) ----
    #
    # A buffer whose vector loads read the same range in every outer iteration (B in a matmul: every row of A reads all of it) is read
    # again from DDR or L2 by each iteration. With --vtcm it is copied into VTCM once, before the loops, and its vector loads read
    # the copy. On a V68 cDSP a [16,1024] @ [1024,256] int32 matmul ran 3x faster with its 1 MB B staged so, the copy included; with a
    # 128 KB B, which stays in L2, staging gained nothing and cost 2 us (docs/notes/uop-hexagon-measure.md, "On a device"). Hence a
    # minimum size, 256 KB by default. Only buffers that are never splatted (scalar loads from VTCM cost ~30 ns each), have affine
    # indexes, are not this iteration's DMA copy already, and fit one descriptor (< 16 MB).
    #
    # The VTCM is the caller's: nfcuop_set_vtcm(base, bytes), 128-byte aligned; a kernel stages only when its copies fit, and otherwise
    # reads the buffers where they are, so a program without VTCM computes the same. The copy goes through nfc_dma_start: the user
    # DMA engine with --dma=udma, the copy shim otherwise. The copy starts at the range's first element rounded down to 32 elements,
    # so a load aligned in the buffer is aligned in the copy.
    STAGE_MAX = (1 << 24) - 1
    STAGE_MIN = 262_144   # --vtcm's default minimum

    def stage_plan(outer, last, ranges, dma, rvars = [])
      return {} if @loads.empty? || last < 1
      r = ranges.reject { |k, _| k == outer }
      at0 = footprint(@loads, r, { outer => 0 })
      atl = footprint(@loads, r, { outer => last })
      plans = {}
      at0.each do |buf, (lo, hi, _numel, bytes)|
        next if dma.key?(buf) || atl[buf][0] != lo || atl[buf][1] != hi
        mine = @loads.select { |b, *| b == buf }
        next if mine.any? { |_, at, g, lanes| lanes != K_LANES || (g.stmts + [at]).any? { |e| e.match?(%r{[/%?]}) } }
        lo -= lo % K_LANES
        n = (hi - lo + 1) * bytes
        next if n < @vtcm_min
        plans[buf] = { lo: lo, bytes: n, esize: bytes, cur: "nfc_stg#{plans.size}" }
      end
      plans.reject! { |_, sg| sg[:bytes] > STAGE_MAX } unless chunk_plan(plans, r, outer, rvars)
      off = 0
      plans.each_value do |sg|
        sg[:off] = off
        off += sg[:kc] ? 2 * sg[:half] : (sg[:bytes] + 127) / 128 * 128
      end
      plans
    end

    # A reduction's staged operands in chunks along a reduced axis (the rows of B along k), two chunks in VTCM at a time: chunk c + 1
    # is copied while the loops compute on chunk c, and an operand larger than the VTCM is staged all the same. Every staged buffer has
    # to read rows that move by a fixed step d along the same reduction variable (the footprint at rv = 0, 1 and its last value). A
    # chunk is about STAGE_CHUNK bytes of rows: kc rows, kc * d a multiple of 32 elements, so each chunk's copy starts aligned where the
    # whole one did. Fills in kc, d, f (the elements of one row's span), rv, rlen, half (bytes per chunk buffer) and kb; nil, with
    # nothing filled in, when there would be one chunk or a buffer's rows do not move so.
    STAGE_CHUNK = 262_144   # --vtcm-chunk's default
    TAIL_ONCE = " && nfc_k0 == 0"   # a scalar tail computes its whole reduction from the buffers: in the first chunk only

    def chunk_plan(plans, r, outer, rvars)
      return nil if plans.empty?
      rvars.each do |rv|
        rlast = r[rv][1]
        next if rlast < 1
        rr = r.reject { |k, _| k == rv }
        f0 = footprint(@loads, rr, { outer => 0, rv => 0 })
        f1 = footprint(@loads, rr, { outer => 0, rv => 1 })
        fl = footprint(@loads, rr, { outer => 0, rv => rlast })
        rows = plans.to_h do |buf, sg|
          lo0, hi0 = f0[buf]
          lo1, hi1 = f1[buf]
          d = lo1 - lo0
          ok = d.positive? && hi1 - lo1 == hi0 - lo0 && fl[buf][0] == lo0 + rlast * d && lo0 - sg[:lo] < K_LANES
          [buf, ok && { d: d, f: hi0 - sg[:lo] + 1 }]
        end
        next unless rows.values.all?
        row_bytes = plans.sum { |buf, sg| rows[buf][:d] * sg[:esize] }
        q = rows.values.map { |x| K_LANES / K_LANES.gcd(x[:d]) }.reduce(1) { |x, y| x.lcm(y) }
        kc = [@vtcm_chunk / row_bytes, 1].max
        kc = (kc + q - 1) / q * q
        return nil if kc > rlast   # one chunk: staged whole
        spans = plans.to_h { |buf, sg| [buf, ((kc - 1) * rows[buf][:d] + rows[buf][:f]) * sg[:esize]] }
        return nil if spans.values.max > STAGE_MAX
        plans.each do |buf, sg|
          sg.merge!(kc: kc, d: rows[buf][:d], f: rows[buf][:f], rv: rv, rlen: rlast + 1, half: (spans[buf] + 127) / 128 * 128,
                    kb: sg[:cur].sub("stg", "kb"))
        end
        return plans
      end
      nil
    end

    # ---- int8 matmuls in vrmpy ----
    #
    # sum_k int32(A[.., k]) * int32(B[k, n]) over int8 A and B, with the lanes along n: HVX's vrmpy multiplies 4 byte pairs per 32-bit
    # lane and adds them up (128 multiply-adds per instruction). A lane needs B[k..k+3, n] as 4 consecutive bytes, so B is first packed
    # 4 rows at a time (pk[k / 4][n][k % 4]); A[.., k..k+3] is 4 consecutive bytes already, one word. The form used is
    # vrmpy(Vu.ub, Rt.b): the vector's bytes unsigned, the scalar register's 4 bytes signed and the same for every lane, so the A word
    # is a scalar operand and needs no splat. B is signed, so it is packed with 128 added (its bytes xor 0x80: B + 128 in 0..255), and
    # sum_k A * (B + 128) = C + 128 * sum_k A: the accumulator starts at -128 * sum_k A[i, k], summed once per row. Every sum wraps as
    # an int32 sum does (and the exact values fit anyway), so this is the interpreter's value bit for bit.

    # The int8 buffer and flat index an int32 operand reads through movement ops and one int8 -> int32 cast: [buffer, flat, node], or nil.
    # Movements and the cast are followed even where they are stored as buffers, since they only change indices.
    def trace8(node, idx, g, cast)
      # (a cast stored as an int32 buffer, because other kernels use it, is read from its int8 source all the same)
      return trace8(node.src[0], idx, g, true) if node.op == "CAST" && !cast && node.dtype == "int32" && node.src[0].dtype == "int8"
      return nil unless node.dtype == (cast ? "int8" : "int32")
      # an int32 movement stored as a buffer (other kernels use it) is an index change all the same: read through it
      return [@buf[node], UopGen.flat(idx, node.shape), node] if @real[node] && cast
      return ["in_#{@in_index.fetch(node.name)}", UopGen.flat(idx, node.shape), nil] if node.op == "VAR" && cast
      return nil unless MOVEMENT.include?(node.op)
      s, cond = src_index(node, idx, g)
      cond.empty? ? trace8(node.src[0], s, g, cast) : nil
    end

    def vrmpy_plan(n, idx, l)
      return nil unless n.op == "REDUCE_SUM" && n.dtype == "int32" && n.arg.size == 1 && l.positive?
      ax = n.arg[0]
      src = n.src[0]
      k = src.shape[ax]
      nn = n.shape[l]
      return nil if ax == l || k < 4 || k % 4 != 0 || nn < K_LANES || src.op != "MUL" || @real[src]
      vidx = idx.dup
      vidx[l] = "j"
      sidx, = reduce_index(n, vidx, src.shape)
      ops = (0..1).map do |t|
        g = kgen
        tr = trace8(src.src[t], sidx, g, false) or return nil
        [g, *tr]
      end
      looped = (0...n.shape.size).reject { |d| n.shape[d] == 1 || d == l }
      vars = looped.map { |d| idx[d] } + ["j", "r#{ax}"]
      coef = ops.map do |g, _buf, at, _node|
        return nil if (g.stmts + [at]).any? { |e| e.match?(%r{[/%]}) }   # affine index arithmetic only
        at0 = lambda do |env|
          g.stmts.each do |st|
            nm, e = st.match(/\Aconst \w+ (\w+) = (.*);\z/).captures
            env[nm] = Renderer.ceval(e, env)
          end
          Renderer.ceval(at, env)
        end
        zero = vars.to_h { |v| [v, 0] }
        base = at0[zero.dup]
        [base] + vars.map { |v| at0[zero.merge(v => 1)] - base }
      end
      rj = vars.size - 1   # coefficient index of r (after base: 1 + position)
      jj = vars.size - 2
      a, b = [0, 1].map { |t| [ops[t], coef[t]] }
      a, b = b, a if coef[0][1 + jj] == 1
      ga, abuf, aat, anode = a[0]
      _gb, bbuf, _bat, bnode = b[0]
      ca = a[1]
      cb = b[1]
      return nil unless ca[1 + jj].zero? && ca[1 + rj] == 1 && cb[1 + jj] == 1 && looped.each_index.all? { |t| cb[1 + t].zero? }
      aligned = ca.each_with_index.all? { |c, t| t == 1 + rj || (c % 4).zero? }   # the word at r (a multiple of 4) is aligned
      { ax: ax, k: k, n: nn, ga: ga, a: abuf, a_at: aat, aligned: aligned, b: bbuf, b0: cb[0], stride: cb[1 + rj], nodes: [anode, bnode].compact }
    end

    def vrmpy_kernel(n, out, idx, l, plan, kname)
      kname += " [hvx vrmpy]"
      @kernel_names << kname
      @vector_kernels += 1
      @vrmpy_used = true
      plan[:nodes].each { |u| @last_read[u] = @cur }
      n32 = plan[:n] / K_LANES * K_LANES
      pk = "nfc_pk#{@packs.size}"
      @packs << "static uint8_t #{pk}[#{plan[:k] * n32}] __attribute__((aligned(128)));\n"
      r = "r#{plan[:ax]}"
      @body << "  { /* #{kname} */\n"
      emit(2, "for (#{@ix} #{r} = 0; #{r} < #{plan[:k]}; #{r} += 4) nfc_pack4(&#{pk}[#{r} * #{n32}], &#{plan[:b]}[#{plan[:b0]} + #{r} * #{plan[:stride]}], #{plan[:stride]}, #{n32});")
      depth = 2
      looped = (0...n.shape.size).reject { |d| n.shape[d] == 1 || d == l }
      looped.each do |d|
        emit(depth, "for (#{@ix} #{idx[d]} = 0; #{idx[d]} < #{n.shape[d]}; #{idx[d]}++) {")
        depth += 1
      end
      vidx = idx.dup
      vidx[l] = "j"
      ld4 = plan[:aligned] ? "nfc_ld4a" : "nfc_ld4"
      # the correction, -128 * sum_k A[i, k], once per row (A[i, r] for r < K are K consecutive bytes, from where r = 0)
      emit(depth, "uint32_t asum;")
      emit(depth, "{")
      emit(depth + 1, "const #{@ix} #{r} = 0;")
      plan[:ga].stmts.each { |s| emit(depth + 1, s) }
      emit(depth + 1, "asum = nfc_asum(&#{plan[:a]}[#{plan[:a_at]}], #{plan[:k]}, #{plan[:aligned] ? 1 : 0});")
      emit(depth, "}")
      emit(depth, "const nfc_vi32 vcorr = nfc_vsplat((int32_t)(asum * 0xffffff80u));")
      emit(depth, "#{@ix} j = 0;")
      emit(depth, "for (; j + #{K_LANES} <= #{plan[:n]}; j += #{K_LANES}) {")
      emit(depth + 1, "nfc_vi32 vacc = vcorr;")
      emit(depth + 1, "for (#{@ix} #{r} = 0; #{r} < #{plan[:k]}; #{r} += 4) {")
      plan[:ga].stmts.each { |s| emit(depth + 2, s) }
      emit(depth + 2, "vacc = nfc_vrmpybus_acc(vacc, nfc_vld((const int32_t*)&#{pk}[#{r} * #{n32} + j * 4]), #{ld4}(&#{plan[:a]}[#{plan[:a_at]}]));")
      emit(depth + 1, "}")
      emit(depth + 1, "nfc_vst(&#{out}[#{UopGen.flat(vidx, n.shape)}], vacc);")
      emit(depth, "}")
      emit(depth, "for (; j < #{plan[:n]}; j++) {")
      point(n, out, vidx, depth + 1)
      emit(depth, "}")
      looped.each do
        depth -= 1
        emit(depth, "}")
      end
      @body << "  }\n"
      @kernels += 1
    end

    # With a schedule policy: the kernel's decision (if it can run in vectors), then the kernel with that action's settings.
    def kernel(n, out)
      return kernel_with(n, out) unless @schedule && @vector
      d = schedule_decision(n, out)
      return kernel_with(n, out) unless d
      a = @schedule.act(HexSchedule::SCHEDULE, d)
      st = HexSchedule.settings(a, d)
      keep = [@tile, @vector, @prefetch, @dma, @vtcm_min, @auto]
      @tile, @vector, @prefetch, @dma, @vtcm_min, @auto = st[:tile], st[:vector], st[:prefetch], st[:dma], nil, false
      @sched_dma ||= st[:dma]
      kernel_with(n, out)
      @tile, @vector, @prefetch, @dma, @vtcm_min, @auto = keep
    end

    # nil when the kernel has no choice (it is scalar, or an int8 matmul, or a loop nest with no vector form)
    def schedule_decision(n, out)
      shape = n.shape
      r = shape.size
      return nil unless r.positive? && n.dtype == "int32"
      l = r - 1
      return nil unless shape[l] >= K_LANES && !(REDUCE.include?(n.op) && n.arg.include?(l))
      idx = shape.each_with_index.map { |d, k| d == 1 ? "0" : "i#{k}" }
      return nil if vrmpy_plan(n, idx, l)
      vidx = idx.dup
      vidx[l] = "j"
      @cur = @kernels
      @loads = []
      begin
        vector_body(n, out, vidx, 0)
      rescue NoVector
        return nil
      end
      loads = @loads.size
      m = (0...l).select { |k| shape[k] > 1 }.max || -1
      rlen = REDUCE.include?(n.op) ? n.arg.reduce(1) { |acc, a| acc * n.src[0].shape[a] } : 1
      outer = (0...l).reduce(1) { |acc, k| acc * shape[k] }
      HexSchedule::Decision.new(REDUCE.include?(n.op), UopGen.numel(shape), shape[l], outer, rlen, loads,
                                REDUCE.include?(n.op) && m >= 0 && shape[m] >= 2)
    ensure
      @loads = nil
    end

    def kernel_with(n, out)
      shape = n.shape
      r = shape.size
      @cur = @kernels
      @defs[n] = @cur
      kname = "#{n.op} #{n.dtype}[#{shape.join(",")}]"
      idx = shape.each_with_index.map { |d, k| d == 1 ? "0" : "i#{k}" }
      l = r.positive? ? r - 1 : 0
      vidx = idx.dup
      vidx[l] = "j" if r.positive?
      if @hex && @vector && (plan = vrmpy_plan(n, idx, l))
        vrmpy_kernel(n, out, idx, l, plan, kname)
        return
      end
      # Hexagon: the innermost dimension in vectors, when every part of the loop nest has a vector form (tried here, then rendered)
      vec = @hex && @vector && r.positive? && n.dtype == "int32" && shape[l] >= K_LANES && !(REDUCE.include?(n.op) && n.arg.include?(l))
      if vec
        begin
          vector_body(n, out, vidx, 0)
        rescue NoVector
          vec = false
        end
      end
      # register tiling: the innermost output dimension above the lanes with more than one element (a reduced one has one)
      m = (0...l).select { |k| shape[k] > 1 }.max || -1
      tiled = vec && @tile > 1 && REDUCE.include?(n.op) && m >= 0 && shape[m] >= @tile
      if tiled
        begin
          tiled_body(n, out, vidx, m, 0)
        rescue NoVector
          tiled = false
        end
      end
      kname += " [hvx]" if vec
      kname += " [tile #{@tile}]" if tiled
      depth = 2
      # A reduction on the host whose innermost output dimension is long: the reduction loops go outside it, so that the loop over that
      # dimension accumulates a row of outputs at once (nfcuop_cgen.cpp, kernel(): the same text). Each element sees the same terms in
      # the same order, starting from the first, so the values are the plain loop's bit for bit.
      inter = !@hex && !vec && REDUCE.include?(n.op) && r.positive? && shape[l] >= 8 && !reduce_index(n, idx, n.src[0].shape)[1].empty?
      looped = (0...r).reject { |k| shape[k] == 1 || (vec && k == l) || (tiled && k == m) || (inter && k == l) }
      pre = inner = []
      dma = {}
      stage = {}
      # what this kernel uses: --auto picks the copies for a reduction (its rows of A streamed, B staged) and l2fetch for the rest
      kdma = @auto ? REDUCE.include?(n.op) : @dma
      kpre = @auto ? !kdma : @prefetch
      if (kpre || kdma || @vtcm_min) && vec
        @loads = []
        tiled ? tiled_body(n, out, vidx, m, 0) : vector_body(n, out, vidx, 0)
        ranges = looped.to_h { |k| [idx[k], [0, shape[k] - 1]] }
        ranges["j"] = [0, (shape[l] / K_LANES - 1) * K_LANES]
        ranges[idx[m]] = [0, shape[m] - @tile] if tiled
        n.arg.each { |a| ranges["r#{a}"] = [0, n.src[0].shape[a] - 1] if n.src[0].shape[a] > 1 } if REDUCE.include?(n.op)
        outer, step, last = if looped.any? then [idx[looped[0]], 1, shape[looped[0]] - 1]
                            elsif tiled then [idx[m], @tile, (shape[m] - @tile) / @tile * @tile]
                            end
        dma_bufs_before = @dma_bufs.size
        dma = dma_plan(outer, last, ranges) if kdma && looped.any?
        rvars = REDUCE.include?(n.op) ? n.arg.map { |a| "r#{a}" }.select { |v| ranges.key?(v) } : []
        stage = @vtcm_min && outer ? stage_plan(outer, last, ranges, dma, rvars) : {}
        if stage.values.any? { |sg| sg[:kc] } && dma.any?
          # chunked: no double-buffered row copies, whose wait at every row would wait for the next chunk's copy too (a wait is for
          # every copy started); the kernel reads its other operands where they are
          dma = {}
          @dma_bufs.pop(@dma_bufs.size - dma_bufs_before)
          stage = stage_plan(outer, last, ranges, dma, rvars)
        end
        @aligned, @aligned_vars = aligned_loads(ranges.keys, dma), ranges.keys if kdma || stage.any?
        pre, inner = kpre ? prefetch_lines(n, outer, step, last, ranges, dma.merge(stage)) : [[], []]
        @l2fetch_used ||= pre.any? || inner.any?
        @loads = nil
        inner_at = looped.any? ? :looped : :tiled
      end
      unless dma.empty?
        kname += " [dma]"
        pre = dma.map { |b, d| "nfc_dma_start(#{d[:buf]}, &#{b}[#{d[:lo0]}], #{d[:bytes]});" } + pre
        o = dma.values[0][:outer]
        inner = ["nfc_dma_wait();"] + dma.flat_map do |b, d|
          ["const int32_t* #{d[:cur]} = #{d[:buf]} + (#{o} & 1) * #{d[:half]};",
           "if (#{o} + 1 <= #{d[:last]}) nfc_dma_start(#{d[:buf]} + ((#{o} + 1) & 1) * #{d[:half]}, &#{b}[#{d[:lo0]} + (#{o} + 1) * #{d[:d]}], #{d[:bytes]});"]
        end + inner
        @remap = dma
      end
      chunk = stage.values.find { |sg| sg[:kc] }
      unless stage.empty?
        kname += chunk ? " [vtcm chunks #{chunk[:kc]}]" : " [vtcm]"
        need = stage.values.sum { |sg| sg[:kc] ? 2 * sg[:half] : (sg[:bytes] + 127) / 128 * 128 }
        @vtcm_need = [@vtcm_need, need].max
        @stage_max = [@stage_max, stage.size].max
        if chunk
          # the chunk loop: wait for chunk c (started before the loop, or by chunk c - 1), start chunk c + 1, compute on chunk c
          kc, rl = chunk[:kc], chunk[:rlen]
          span = ->(sg, rows) { "((#{rows}) - 1) * #{sg[:d] * sg[:esize]} + #{sg[:f] * sg[:esize]}" }
          decls = ["const int nfc_chk = nfc_vtcm_bytes >= #{need};", "const #{@ix} nfc_kc = nfc_chk ? #{kc} : #{rl};"] +
                  stage.flat_map { |b, sg| ["const int32_t* #{sg[:cur]} = #{b};", "#{@ix} #{sg[:kb]} = 0;"] }
          first = stage.map { |b, sg| "  nfc_dma_start(nfc_vtcm + #{sg[:off]}, &#{b}[#{sg[:lo]}], #{span[sg, kc]});" }
          pre = decls + ["if (nfc_chk) {", *first, "}"] + pre
          lines = ["const #{@ix} nfc_k1 = nfc_k0 + nfc_kc < #{rl} ? nfc_k0 + nfc_kc : #{rl};", "if (nfc_chk) {", "  nfc_dma_wait();"]
          stage.each do |b, sg|
            at = ->(k) { "nfc_vtcm + #{sg[:off]} + #{k} * #{sg[:half]}" }
            lines << "  #{sg[:cur]} = (const int32_t*)(#{at["((nfc_k0 / nfc_kc) & 1)"]}); #{sg[:kb]} = #{sg[:lo]} + nfc_k0 * #{sg[:d]};"
            lines << "  if (nfc_k1 < #{rl}) nfc_dma_start(#{at["(((nfc_k0 / nfc_kc) + 1) & 1)"]}, &#{b}[#{sg[:lo]} + nfc_k1 * #{sg[:d]}], " \
                     "#{span[sg, "nfc_k1 + nfc_kc < #{rl} ? nfc_kc : #{rl} - nfc_k1"]});"
          end
          @chunk = { ax: chunk[:rv], rlen: rl, lines: lines + ["}"] }
        else
          decls = stage.map { |b, sg| "const int32_t* #{sg[:cur]} = &#{b}[#{sg[:lo]}];" }
          starts = stage.map do |b, sg|
            "#{sg[:cur]} = (const int32_t*)(nfc_vtcm + #{sg[:off]}); nfc_dma_start(nfc_vtcm + #{sg[:off]}, &#{b}[#{sg[:lo]}], #{sg[:bytes]});"
          end
          wait = dma.empty? ? ["  nfc_dma_wait();"] : []   # else the loop's first wait, which waits for every copy started
          pre = decls + ["if (nfc_vtcm_bytes >= #{need}) {", *starts.map { |x| "  #{x}" }, *wait, "}"] + pre
        end
        @stage = stage
      end
      @kernel_names << kname
      @body << "  { /* #{kname} */\n"
      pre.each { |s| emit(depth, s) }
      if @chunk
        emit(depth, "for (#{@ix} nfc_k0 = 0; nfc_k0 < #{@chunk[:rlen]}; nfc_k0 += nfc_kc) {")
        depth += 1
        @chunk[:lines].each { |s| emit(depth, s) }
      end
      looped.each_with_index do |k, i|
        emit(depth, "for (#{@ix} #{idx[k]} = 0; #{idx[k]} < #{shape[k]}; #{idx[k]}++) {")
        depth += 1
        inner.each { |s| emit(depth, s) } if i.zero?
      end
      if tiled
        @vector_kernels += 1
        @tiled_kernels += 1
        im = idx[m]
        emit(depth, "#{@ix} #{im} = 0;")
        emit(depth, "for (; #{im} + #{@tile} <= #{shape[m]}; #{im} += #{@tile}) {")
        inner.each { |s| emit(depth + 1, s) } if inner_at == :tiled
        body = tiled_body(n, out, vidx, m, depth + 2)
        emit(depth + 1, "#{@ix} j = 0;")
        emit(depth + 1, "for (; j + #{K_LANES} <= #{shape[l]}; j += #{K_LANES}) {")
        body.each { |d, s| emit(d, s) }
        emit(depth + 1, "}")
        emit(depth + 1, "for (; j < #{shape[l]}#{TAIL_ONCE if @chunk}; j++) {")
        @tile.times { |t| point(n, out, tile_row(vidx, m, t), depth + 2) }
        emit(depth + 1, "}")
        emit(depth, "}")
        emit(depth, "for (; #{im} < #{shape[m]}; #{im}++) {")   # the rows left over
        vector_loop(n, out, idx, depth + 1)
        emit(depth, "}")
      elsif inter
        src = n.src[0]
        sidx, rl = reduce_index(n, idx, src.shape)
        g = kgen
        v = elem(src, sidx, g)
        slot = "#{out}[#{UopGen.flat(idx, shape)}]"
        d2 = depth
        rl.each do |ax|
          emit(d2, "for (#{@ix} r#{ax} = 0; r#{ax} < #{src.shape[ax]}; r#{ax}++) {")
          d2 += 1
        end
        add = UopGen.alu2(n.op == "REDUCE_SUM" ? "ADD" : "MAX", n.dtype, slot, "v")
        add = "nfc_cnan_#{SFX[n.dtype]}(#{add})" if @canon && UopGen.float?(n.dtype)
        [[true, "if (#{rl.map { |ax| "r#{ax} == 0" }.join(" && ")}) {", "v"], [false, "} else {", add]].each do |_, head, rhs|
          emit(d2, head)
          emit(d2 + 1, "for (#{@ix} #{idx[l]} = 0; #{idx[l]} < #{shape[l]}; #{idx[l]}++) {")
          g.stmts.each { |st| emit(d2 + 2, st) }
          emit(d2 + 2, "#{CTYPE[n.dtype]} v = #{v};")
          emit(d2 + 2, "#{slot} = #{rhs};")
          emit(d2 + 1, "}")
        end
        emit(d2, "}")
        rl.size.times { emit(d2 -= 1, "}") }
      elsif vec
        @vector_kernels += 1
        vector_loop(n, out, idx, depth)
      else
        point(n, out, idx, depth)
      end
      looped.each do
        depth -= 1
        emit(depth, "}")
      end
      if @chunk
        depth -= 1
        emit(depth, "}")
      end
      @body << "  }\n"
      @kernels += 1
      @remap = nil
      @chunk = nil
      @stage = nil
      @aligned = nil
    end

    def cheap?(n) = MLGO.cheap?(n, @real)

    def run
      order = @g.nodes
      roots = @g.roots
      raise RenderError, "render_c: no outputs" if roots.empty?
      if @hex
        order.each do |u|
          raise RenderError, "render_hexagon: [#{u.shape.join(",")}] has more than 2^31 - 1 elements" if UopGen.numel(u.shape) > 2**31 - 1
        end
      end
      # what is stored in a buffer: an output, a reduction, or a node used twice that is more than an index change of a stored one
      # (the last is the fusion policy's decision: MLGO.plan, which stores every such node by default)
      MLGO.plan(@g, @fusion).real.each { |u, stored| @real[u] = true if stored }
      # buffers: outputs first (a repeated root is a copy of its first occurrence), then temporaries
      out_slot = {}.compare_by_identity
      dup = []
      roots.each_with_index { |r, k| out_slot.key?(r) ? dup << [r, k] : out_slot[r] = k }
      temps = []
      order.each do |u|
        next unless @real[u]
        if out_slot.key?(u)
          @buf[u] = "o#{out_slot[u]}"
        else
          @buf[u] = "tmp#{temps.size}"
          temps << u
        end
      end
      order.each { |u| kernel(u, @buf[u]) if @real[u] }
      dup.each do |r, k|
        @body << "  #{@hex ? "__builtin_memcpy" : "memcpy"}(o#{k}, #{@buf[r]}, sizeof(#{CTYPE[r.dtype]}) * #{UopGen.numel(r.shape)});\n"
      end
      # placement: each intermediate is live from the kernel that writes it to the last that reads it, and shares the one arena
      # (at 128 bytes with --overlap=dma, so an intermediate starts aligned for its aligned loads: aligned_loads)
      align = @dma || @sched_dma ? 128 : K_ALIGN
      tensors = temps.each_with_index.map do |u, t|
        size = (UopGen.numel(u.shape) * BYTES[u.dtype] + align - 1) / align * align
        start = @defs[u]
        [format("%08d", t), size, start, [start, @last_read.fetch(u, start)].max]
      end
      offsets, arena = UopGen.plan_arena(tensors, align)
      @temporaries = temps.size
      @arena_bytes = arena
      decl = +""
      release = +""
      if @hex && arena.positive?
        decl << "  uint8_t* arena = nfc_arena;\n"
      elsif arena.positive?
        decl << "  uint8_t* arena = (uint8_t*)malloc(#{arena});\n  if (!arena) rc = 1;\n"
        release << "  free(arena);\n"
      end
      decl << "#if defined(NFC_VTCM_TEST)\n  if (!nfc_vtcm) nfcuop_set_vtcm(nfc_vtcm_test, NFC_VTCM_NEED);\n#endif\n" if @stage_max.positive?
      decl << "  if (rc) goto done;\n"
      temps.each_with_index do |u, t|
        ct = CTYPE[u.dtype]
        decl << "  #{ct}* tmp#{t} = (#{ct}*)(arena + #{offsets[format("%08d", t)]});\n"
      end
      src = +""
      if @hex
        src << "/* generated by scripts/uopgen (render_hexagon): #{@kernels} loop nest(s), #{@vector_kernels} in HVX vectors, " \
               "#{temps.size} intermediate buffer(s) (#{arena} static arena byte(s)) */\n"
        src << HEX_PRELUDE << HVX::PRELUDE
        src << HVX::PREFETCH if @l2fetch_used
        src << HVX::VRMPY << @packs.join if @vrmpy_used
        src << (@udma ? HVX.udma(@dma_bufs.size + @stage_max + 2) : HVX::DMA) << @dma_bufs.join if @dma_bufs.any? || @stage_max.positive?
        src << HVX.vtcm(@vtcm_need) if @stage_max.positive?
        src << HVX::ALIGNED if @aligned_used
        src << "static uint8_t nfc_arena[#{arena}] __attribute__((aligned(128)));\n" if arena.positive?
        src << "\n"
      else
        src << "/* generated by scripts/uopgen (render_c): #{@kernels} loop nest(s), #{temps.size} intermediate buffer(s) " \
               "(#{arena} arena byte(s), 0 malloc'd) */\n"
        src << "#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n\n"
      end
      src << HELPERS.chomp
      src << CNAN_HELPERS if @canon
      src << I8_HELPERS if order.any? { |u| u.dtype == "int8" }   # only in programs with an int8 node, so the others are unchanged
      src << "\n"
      src << "int nfcuop_run(const void* const* in, void* const* out) {\n  int rc = 0;\n"
      vars = order.select { |u| u.op == "VAR" }.to_h { |u| [u.name, u] }
      @g.inputs.each_with_index do |name, k|
        ct = CTYPE[vars.fetch(name).dtype]
        src << "  const #{ct}* in_#{k} = (const #{ct}*)in[#{k}];  /* #{name} */\n"
      end
      roots.each_with_index { |r, k| src << "  #{CTYPE[r.dtype]}* o#{k} = (#{CTYPE[r.dtype]}*)out[#{k}];\n" }
      src << decl << @body << "done:\n" << release << "  return rc;\n}\n"
      @source = src
      self
    end
  end

  HEX_PRELUDE = <<~'C'
    #include <stdint.h>
    #define NAN __builtin_nan("")
    #define INFINITY __builtin_inf()
    #if defined(__hexagon__)
    double __hexagon_sqrt(double);   /* build/hexagon/rt.s (compiler-rt) */
    #define nfc_sqrt __hexagon_sqrt
    #else
    #define nfc_sqrt __builtin_sqrt
    #endif
  C

  I8_HELPERS = <<~'C'
    static inline int8_t nfc_max_i8(int8_t a, int8_t b) { return a > b ? a : b; }
    static inline int8_t nfc_idiv_i8(int8_t a, int8_t b) { return b == 0 ? 0 : (int8_t)(uint8_t)(uint32_t)(a / b); }
    static inline int8_t nfc_mod_i8(int8_t a, int8_t b) { return (b == 0 || b == -1) ? 0 : (int8_t)(a % b); }
    static inline int8_t nfc_shl_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? 0 : (int8_t)(uint8_t)((uint32_t)a << c); }
    static inline int8_t nfc_shr_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? (a < 0 ? -1 : 0) : (int8_t)(a >> c); }
    static inline int8_t nfc_wrap8(int64_t v) { return (int8_t)(uint8_t)(uint64_t)v; }
    static inline int8_t nfc_f2i8(double v) { if (v != v) return 0; if (v >= 127.0) return 127; if (v <= -128.0) return -128; return (int8_t)v; }
  C

  CNAN_HELPERS = <<~'C'
    static inline float nfc_cnan_f32(float v) { return v != v ? __builtin_nanf("") : v; }
    static inline double nfc_cnan_f64(double v) { return v != v ? __builtin_nan("") : v; }
  C

  HELPERS = <<~'C' + "\n"
    static inline int32_t nfc_max_i32(int32_t a, int32_t b) { return a > b ? a : b; }
    static inline int64_t nfc_max_i64(int64_t a, int64_t b) { return a > b ? a : b; }
    static inline float nfc_max_f32(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }
    static inline double nfc_max_f64(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }
    static inline uint8_t nfc_max_u8(uint8_t a, uint8_t b) { return a > b ? a : b; }
    static inline int32_t nfc_idiv_i32(int32_t a, int32_t b) { return b == 0 ? 0 : b == -1 ? (int32_t)((uint32_t)0 - (uint32_t)a) : a / b; }
    static inline int64_t nfc_idiv_i64(int64_t a, int64_t b) { return b == 0 ? 0 : b == -1 ? (int64_t)((uint64_t)0 - (uint64_t)a) : a / b; }
    static inline int32_t nfc_shl_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? 0 : (int32_t)((uint32_t)a << c); }
    static inline int32_t nfc_shr_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }
    static inline int64_t nfc_shl_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? 0 : (int64_t)((uint64_t)a << c); }
    static inline int64_t nfc_shr_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }
    static inline int32_t nfc_mod_i32(int32_t a, int32_t b) { return (b == 0 || b == -1) ? 0 : a % b; }
    static inline int64_t nfc_mod_i64(int64_t a, int64_t b) { return (b == 0 || b == -1) ? 0 : a % b; }
    static inline int32_t nfc_wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }
    static inline int32_t nfc_f2i32(double v) { if (v != v) return 0; if (v >= 2147483647.0) return INT32_MAX; if (v <= -2147483648.0) return INT32_MIN; return (int32_t)v; }
    static inline int64_t nfc_f2i64(double v) { if (v != v) return 0; if (v >= 9223372036854775808.0) return INT64_MAX; if (v <= -9223372036854775808.0) return INT64_MIN; return (int64_t)v; }
  C
end
