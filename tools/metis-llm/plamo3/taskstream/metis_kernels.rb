# frozen_string_literal: true
# The fused PLaMo model's kernels (fused_build.py) as task streams of our own, for one AI core each: what AxScript and alto
# make of metis_gemm.source / source_band, swiglu_kernel.source (band), layer_kernels.nq_source and post_kernels.gmax_source.
#
# Each returns a Kernel: its tasks, its L1 bytes and its DDR arguments' sizes. The schedule is alto's, task for task (the GEMMs,
# the MLP and gmax come out as the same words; nq's DPU program is scheduled by metis_dpu.rb).
#
# How a block runs: its weights go DDR -> L1 (DMA 2 / 3) while the block before computes, L1 -> IMC (m_ifd_w, m_mvmprg),
# then a row's hi and lo int8 parts through the IMC (m_ifd_0, m_mvmexe), the partial sums of the IMC's 8-tile groups added
# (m_iau), both parts scaled and added in the DPU, and the fp16 rows into L1 (m_odr), which tells the task handler.
require_relative "../../../../scripts/uopgen/targets/metis_tasks"
require_relative "../../../../scripts/uopgen/targets/metis_dpu"

module MetisKernels
  module_function

  PW = 64 # bytes of a memory word
  F16 = 128 # bytes of 64 fp16
  F32 = 256
  OUT_L1 = 1536 * 1024 # an output buffer's most bytes
  Kernel = MetisTasks::Kernel

  # The task list with the idioms the kernels share.
  class Tasks
    attr_reader :list

    def initialize = @list = []

    def l1(off) = [:l1, off]

    def dma(ch, transfers) = @list << { type: :start_dma, ch:, transfers: }

    # (nil: the second channel of a copy that used one)
    def wait(*chs) = chs.compact.each { |ch| @list << { type: :poll_dma, ch: } }

    # Copy `rows` pieces of `bytes`, `ss` / `ds` bytes apart, over the channels ch, ch + 1; returns the channels to wait for.
    # A few big pieces: half the bytes a channel. Many: one channel in tasks of 32 (pieces under 2 KB), or both in turns.
    def copy(ch, src, dst, bytes, rows = 1, ss = bytes, ds = bytes)
      rows, bytes = 1, rows * bytes if ss == bytes && ds == bytes
      at = Array.new(rows) { |r| [[src[0], src[1] + r * ss], [dst[0], dst[1] + r * ds], bytes] }
      return copy_halves(ch, at) if bytes >= 38_400
      return dma(ch, at) && [ch] if rows == 1
      if bytes < 2048
        at.each_slice(32) { |t| dma(ch, t) }
        [ch]
      else
        tasks = at.each_slice(16).to_a
        tasks.each_with_index { |t, i| dma(ch + i % 2, t) }
        [ch, ch + 1].first(tasks.size)
      end
    end

    def copy_halves(ch, at)
      half = at.sum { |_, _, n| n } / 2
      raise ArgumentError, "a copy of #{2 * half} bytes" unless half % PW == 0
      parts = [[], []]
      done = 0
      at.each do |s, d, n|
        first = [[half - done, 0].max, n].min
        parts[0] << [s, d, first] if first > 0
        parts[1] << [[s[0], s[1] + first], [d[0], d[1] + first], n - first] if first < n
        done += n
      end
      parts.each_with_index { |t, i| dma(ch + i, t) }
      [ch, ch + 1]
    end

    def load(target, payload) = @list << { type: :instruction, target:, offset: 0, payload: }

    def cmd(target, format, produce: [], consume: [], **fields)
      @list << { type: :command, target:, format:, produce:, consume:, **fields }
    end

    def linear(target, off, bytes, **tok) = cmd(target, :linear, mem_baseaddr: l1(off), compression: 0, length: bytes / PW, **tok)

    # A buffer of `size` bytes through the module's dim / loop definitions from `dim` and `loop` on.
    def defb(target, off, size, dim, loop, n, offset: 0, **tok)
      cmd(target, :def_based, mem_baseaddr: l1(off), pad_val: 0, mask_start: 0, mask_end: 64, mem_offset: offset,
                              ring_buf_size: 0, dim_def_ptr: dim, loop_def_ptr: loop, num_dim: n, vect_dim: n - 1, vtrsp_mode: 0,
                              pad_mode: 0, mem_bsize: size, **tok)
    end

    # Wait until a module's command that produced a :sw token is done.
    def done(target) = @list << { type: :token, mode: :consume, targets: [target] }
  end

  def dim(from, to, stride) = { format: :dim_def, dim_offset: from, dim_width: to, mem_stride: stride }

  def loop1(n) = nest(1, 0, n, 1)

  def nest(n, by, outer, outer_by) = { format: :loop_def, inner_length: n, inner_stride: by, outer_length: outer, outer_stride: outer_by }

  def op1(opcode, dst, a) = { format: :one_input_op, opcode:, dst:, src0: a }

  def op2(opcode, dst, a, b) = { format: :two_input_op, opcode:, dst:, src0: a, src1: b }

  def fma(dst, a, b, c) = { format: :three_input_op, opcode: 2, dst:, src0: a, src1: b, src2: c }

  # ---- the IMC: K / 64 tiles by `band` column blocks, in groups of 8 tiles (an IMC instruction's most)

  class Imc
    attr_reader :groups, :load_bytes

    def initialize(tiles, band)
      raise ArgumentError, "#{tiles} tiles by #{band}" unless tiles % 8 == 0 && tiles * band <= 256 && [1, 2].include?(band)
      @tiles, @band = tiles, band
      @groups = tiles / 8
      @group_bytes = 8 * 64 * 64 * band
      @load_bytes = @groups * @group_bytes
    end

    def tile(g) = { a_s: g * @band / 8, a_u_pw: 0, a_t_pw: g * @band % 8, wb_u_pw: 7, wb_t_pw: @band - 1 }

    def exe_program = Array.new(@groups) { |g| tile(g) }

    # Sum a column's groups: they arrive column by column within a group.
    def iau_program
      n = @groups * @band
      op = ->(opcode, dst, a, b) { { opcode:, rfs: 0, dst:, src0: a, src1: b } }
      Array.new(@band) { |b| op.(1, b, 10, b) } + (@band...n).map { |i| op.(4, i % 8, (i - @band) % 8, 10) } +
        Array.new(@band) { |b| op.(1, 10 - @band + b, (n - @band + b) % 8, 10 - @band + b) }
    end

    def ifd_w_program
      dims = (1...@groups).map { |g| MetisKernels.dim(g * @group_bytes / PW, (g + 1) * @group_bytes / PW, PW) }
      [dims[0], MetisKernels.loop1(@group_bytes / PW), *dims[1..]]
    end

    # The weights at L1 `off` into the array; then `passes` input rows' worth of products.
    def program(t, off)
      @groups.times do |g|
        if g.zero? then t.linear(:m_ifd_w, off, @group_bytes)
        else t.defb(:m_ifd_w, off, @load_bytes, g == 1 ? 0 : g, 1, 1)
        end
        t.cmd(:m_mvmprg, :standard, produce: g == @groups - 1 ? [:m_mvmexe] : [], **tile(g))
      end
    end

    def execute(t, passes)
      t.cmd(:m_mvmexe, :standard, consume: [:m_mvmprg], loop_start: 0, loop_len: @groups, loop_iter: passes)
      t.cmd(:m_iau, :standard, loop_start: 0, loop_len: (@groups + 1) * @band, loop_iter: passes)
    end
  end

  # ---- y = (hi + lo / 254) W 2^-12 (metis_gemm.source / source_band)

  # x [2 M, K] int8 (a row's hi and lo part), with sx_pad then sx [M, 64 sx_pad] fp32 (y times the row's scale); W [K, N]
  # int8 in bands of `band` column blocks, then the DPU's constants; y [M, N] fp16 in rows of n_out columns.
  def gemm(k, n, m, band: 1, n_out: n, sx_pad: 0)
    imc = Imc.new(k / 64, band)
    blocks = n / 64 / band
    raise ArgumentError, "K #{k}, N #{n}" unless k % 512 == 0 && n % (64 * band) == 0 && blocks.even?
    pass = 2.step(blocks, 2).select { |d| blocks % d == 0 && (m * d * band * F16 <= OUT_L1 || d == 2) }.max # blocks a pass
    row = pass * band * F16
    wb = imc.load_bytes
    # L1: the constants, weight slot b, [slot a,] y, x, [sx, slot a]
    at = { c: 0, b: 512 }
    end_ = 512 + wb
    place = ->(name, bytes) { at[name] = end_; end_ += bytes }
    place.(:a, wb) if band == 1
    place.(:o, m * row)
    place.(:x, 2 * m * k)
    place.(:sx, m * F32) if sx_pad > 0
    place.(:a, wb) if band > 1
    dpu, init = gemm_dpu(band, sx_pad > 0)
    t = Tasks.new
    ch = t.copy(0, [:ddr_input, 0], t.l1(at[:x]), 2 * m * k)
    t.load(:m_ifd_w, imc.ifd_w_program)
    t.wait(ch[0])
    t.load(:m_odr, [dim(0, m, row), dim(0, 2 * band, PW), loop1(m), loop1(2 * band)])
    t.wait(ch[1])
    if sx_pad > 0
      t.copy(0, [:ddr_input, 2 * m * k], t.l1(at[:sx]), F32, m, sx_pad * F32, F32)
      t.load(:m_dpu, dpu)
      t.wait(0)
    end
    fetch = ->(b, slot) { t.copy(2, [:ddr_constant, b * wb], t.l1(at[slot]), wb) }
    fetch.(0, :a)
    t.load(:m_mvmexe, imc.exe_program)
    t.wait(2)
    t.load(:m_iau, imc.iau_program)
    t.wait(3)
    blocks.times do |b|
      fetch.([b + 1, blocks - 1].min, b.even? ? :b : :a)
      t.copy(0, [:ddr_constant, blocks * wb], t.l1(at[:c]), 512)
      t.load(:m_dpu, dpu) if b.zero? && sx_pad.zero?
      t.wait(0)
      imc.program(t, at[b.even? ? :a : :b])
      t.linear(:m_ifd_0, at[:x], 2 * m * k)
      imc.execute(t, 2 * m)
      t.linear(:m_ifd_1, at[:c], 512)
      t.linear(:m_ifd_1, at[:sx], m * F32) if sx_pad > 0
      t.cmd(:m_dpu, :standard, init_start: 0, init_len: init, loop_start: init, loop_len: dpu.size - init, loop_iter: m)
      t.defb(:m_odr, at[:o], m * row, 0, 2, 2, offset: b % pass * band * F16, produce: [:sw])
      t.done(:m_odr)
      t.wait(2, 3)
      next unless b % pass == pass - 1
      t.wait(*t.copy(0, t.l1(at[:o]), [:ddr_output, b / pass * row], row, m, row, n_out * 2))
    end
    Kernel.new(t.list, end_, { ddr_input: 2 * m * k + m * sx_pad * F32, ddr_output: m * n_out * 2,
                               ddr_constant: blocks * wb + 512 })
  end

  # r64 = 1 / 254, r65 = 2^-12; a row: its hi sums (a column block each), then its lo sums
  def gemm_dpu(band, sx)
    init = [op1(0, 64, 18), op1(0, 65, 18)]
    loop_ =
      if band == 1 then [op1(0, 32, 0), fma(33, 0, 64, 32), op2(4, 17, 33, 65)]
      elsif sx
        [op1(0, 32, 18), op1(0, 33, 0), op1(0, 34, 0), fma(35, 0, 64, 33), fma(37, 0, 64, 34), op2(4, 36, 35, 65),
         op2(4, 38, 37, 65), op2(4, 1, 36, 32), op2(4, 17, 38, 32)]
      else
        [op1(0, 32, 0), op1(0, 33, 0), fma(34, 0, 64, 32), fma(35, 0, 64, 33), op2(4, 1, 34, 65), op2(4, 17, 35, 65)]
      end
    raise ArgumentError, "sx with one column block a load" if sx && band == 1
    [init + loop_, init.size]
  end

  # ---- the MLP (swiglu_kernel.source, band): x [2 M, K] int8, sx -> silu(x Wg sg) (x Wu su) -> 3 int8 parts -> down

  PARTS = 3
  SILU_LUTS = 2
  MLP_KC = 5 # ROUND, 254, 1 / 254, 254^-2, 2^-12

  def mlp(k, i, nd, m, sx_pad:, chunks:)
    nb = i / 64
    raise ArgumentError, "I #{i}: two column blocks a chunk" unless nb == 2 * chunks && nd % 256 == 0
    imc = Imc.new(k / 64, 2)
    imd = Imc.new(nb, 2)
    wb, wd = imc.load_bytes, imd.load_bytes
    scales = (SILU_LUTS + MLP_KC + 2 * nb) * F32
    base = 2 * chunks * wb # down's weights in the constant pool
    c_scales = base + nd / 128 * wd
    c_lit = c_scales + scales
    # L1: while gate / up run: [literal, slot b, g and u, x, sx, slot a]; then down's slots and y in their place
    b = F32
    gu = b + wb
    x = gu + m * 4 * F32
    sx = x + 2 * m * k
    a = sx + m * F32
    scl = a + wb
    q = scl + scales
    l1 = q + m * nb * PARTS * PW
    act = 0 # over the literal and slot b, free then
    y = 2 * wd
    raise ArgumentError, "L1: y over the scales" if y + m * nd * 2 > scl
    qrow = nb * PARTS # words of a row of q
    qlast = (m - 1) * qrow
    init = [op1(0, 64, 18)]
    gate = [op1(0, 32, 18), op1(0, 33, 0), op1(0, 34, 0), fma(35, 0, 64, 33), fma(36, 0, 64, 34), op2(4, 2, 35, 32),
            op2(4, 18, 36, 32)]
    down = [op1(0, 32, 0), op1(0, 33, 0), op1(0, 34, 18), op1(0, 37, 18), fma(35, 0, 34, 32), fma(36, 0, 34, 33), op1(0, 32, 18),
            fma(38, 0, 37, 35), fma(39, 0, 37, 36), op2(4, 1, 38, 32), op2(4, 17, 39, 32)]
    # g = v sg, u = v su, r = lut0(g) + lut1(g), act = r u
    glu = [op2(4, 32, 2, 18), op2(4, 33, 2, 18), op2(14, 34, 32, 64), op2(14, 35, 32, 65), op2(5, 36, 34, 35), op2(4, 17, 36, 33)]
    # p0 = round(v), v = (v - p0) 254, p1 = round(v), p2 = (v - p1) 254 (the int8 cast rounds and saturates)
    parts = [op1(0, 32, 1), op2(5, 33, 32, 64), op2(6, 34, 33, 64), op1(0, 0, 34), op2(6, 35, 32, 34), op2(4, 36, 35, 65),
             op2(5, 37, 36, 64), op2(6, 38, 37, 64), op1(0, 0, 38), op2(6, 39, 36, 38), op2(4, 16, 39, 65)]
    two = [op1(0, 64, 18), op1(0, 65, 18)]
    t = Tasks.new
    ch = t.copy(0, [:ddr_input, 0], t.l1(x), 2 * m * k)
    t.load(:m_ifd_0, [dim(0, m * qrow - PARTS + 1, PW), dim(0, PARTS, PW), nest(nb, PARTS, m, qrow), loop1(PARTS)])
    t.wait(ch[0])
    t.load(:m_ifd_1, [dim((SILU_LUTS + 2) * 4, (SILU_LUTS + 5) * 4, PW), nest(12, 1, m, 0)])
    t.wait(ch[1])
    t.copy(0, [:ddr_input, 2 * m * k], t.l1(sx), F32, m, sx_pad * F32, F32)
    t.load(:m_iau, imc.iau_program)
    t.wait(0)
    t.copy(0, [:ddr_constant, c_scales], t.l1(scl), scales)
    t.load(:m_mvmexe, imc.exe_program)
    t.wait(0)
    raise ArgumentError, "K and I of other tile counts" unless imd.groups == imc.groups
    fetch = ->(n, slot) { t.copy(2, [:ddr_constant, n * wb], t.l1(slot), wb) }
    fetch.(0, a)
    t.load(:m_ifd_w, imc.ifd_w_program)
    t.wait(2)
    t.load(:m_odr, [dim(0, m, 4 * F32), dim(0, 8, PW), loop1(m), loop1(8),
                    dim(0, m, nd * 2), dim(0, 4, PW), loop1(m), loop1(4)])
    t.wait(3)
    c0 = (SILU_LUTS + MLP_KC) * 4 # a chunk's scales: 4 rows of fp32 (gate, up of its two blocks)
    sc_dims = Array.new(chunks) { |c| dim(c0 + 16 * c, c0 + 16 * (c + 1), PW) }
    q_dims = Array.new(chunks) { |c| dim(6 * c, qlast + 6 * (c + 1), PW) }
    chunks.times do |c|
      2.times do |ph|
        fetch.([2 * c + ph + 1, 2 * chunks - 1].min, ph.zero? ? b : a)
        t.copy(0, [:ddr_constant, c_lit], t.l1(0), F32)
        t.load(:m_dpu, init + gate + down) if c.zero? && ph.zero?
        t.wait(0)
        imc.program(t, ph.zero? ? a : b)
        t.linear(:m_ifd_0, x, 2 * m * k)
        imc.execute(t, 2 * m)
        t.linear(:m_ifd_1, 0, F32)
        t.linear(:m_ifd_1, sx, m * F32)
        t.cmd(:m_dpu, :standard, init_start: 0, init_len: 1, loop_start: 1, loop_len: gate.size, loop_iter: m)
        t.defb(:m_odr, gu, m * 4 * F32, 0, 2, 2, offset: ph * 2 * F32, produce: [:sw])
        t.done(:m_odr)
        if c.zero?
          if ph.zero?
            t.load(:d_ifd_0, [dim(0, m, 4 * F32), dim(0, 2, F32), dim(0, 2, 2 * F32), dim(0, 4, PW), loop1(m), loop1(2), loop1(2),
                              loop1(4)])
          else
            t.load(:d_ifd_1, [sc_dims[0], nest(16, 1, m, 0), dim(SILU_LUTS * 4, (SILU_LUTS + 2) * 4, PW), loop1(8), *sc_dims[1..]])
          end
        end
        t.wait(2)
        t.load(*(ph.zero? ? [:d_odr, [q_dims[0], nest(6, 1, m, qrow), *q_dims[1..]]] : [:d_dpu, two + glu + two + parts])) if c.zero?
        t.wait(3)
      end
      # act = silu(g) u, then its int8 parts; the second datapath starts on the first's tokens
      n = 2 * m
      t.defb(:d_ifd_0, gu, m * 4 * F32, 0, 4, 4)
      bypass(t)
      t.linear(:d_ifd_1, scl, SILU_LUTS * F32)
      t.defb(:d_ifd_1, scl, scales, c.zero? ? 0 : 3 + c, 1, 1)
      t.cmd(:d_dpu, :standard, init_start: 0, init_len: 2, loop_start: 2, loop_len: glu.size, loop_iter: n)
      t.linear(:d_odr, act, n * F16, produce: %i[d_ifd_0 d_ifd_1])
      t.linear(:d_ifd_0, act, n * F16, consume: [:d_odr])
      bypass(t)
      t.defb(:d_ifd_1, scl, scales, 2, 3, 1, consume: [:d_odr])
      at = 2 + glu.size
      t.cmd(:d_dpu, :standard, init_start: at, init_len: 2, loop_start: at + 2, loop_len: parts.size, loop_iter: n)
      t.defb(:d_odr, q, m * qrow * PW, c.zero? ? 0 : 1 + c, 1, 1, produce: [:sw])
      t.done(:d_odr)
    end
    bands = nd / 128
    fetch = ->(n, slot) { t.copy(2, [:ddr_constant, base + n * wd], t.l1(slot), wd) }
    fetch.(0, wd)
    t.wait(2, 3)
    bands.times do |j|
      fetch.([j + 1, bands - 1].min, j.even? ? 0 : wd)
      imd.program(t, j.even? ? wd : 0)
      t.defb(:m_ifd_0, q, m * qrow * PW, 0, 2, 2)
      imd.execute(t, PARTS * m)
      t.defb(:m_ifd_1, scl, scales, 0, 1, 1)
      t.cmd(:m_dpu, :loop_only, loop_start: 1 + gate.size, loop_len: down.size, loop_iter: m)
      t.defb(:m_odr, y, m * nd * 2, 4, 6, 2, offset: j * 2 * F16, produce: [:sw])
      t.done(:m_odr)
      t.wait(2, 3)
    end
    t.wait(*t.copy(0, t.l1(y), [:ddr_output, 0], m * nd * 2))
    Kernel.new(t.list, l1, { ddr_input: 2 * m * k + m * sx_pad * F32, ddr_output: m * nd * 2, ddr_constant: c_lit + F32 })
  end

  def bypass(t)
    t.cmd(:d_dwpu, :bypass)
    t.cmd(:d_iau, :bypass)
  end

  # ---- max over groups of GB column blocks of x s, a lane at a time (post_kernels.gmax_source)

  def gmax(m, nb, gb, rows)
    g = nb / gb
    raise ArgumentError, "M #{m}, #{nb} blocks" unless m % rows == 0 && nb % gb == 0 && gb > 5
    sc = rows * nb * F16
    o = sc + nb * F32
    out = rows * g * 2 # words of an iteration's output
    mul = ->(n) { op2(4, n.zero? ? 32 : [33, 35, 37, 39][(n - 1) % 4], 1, 18) }
    dpu = Array.new(5, &mul)
    (gb - 1).times do |n|
      dpu << op2(8, n == gb - 2 ? 17 : [34, 36, 38, 32][n % 4], [32, 34, 36, 38][n % 4], [33, 35, 37, 39][n % 4])
      dpu << mul.(n + 5) if n + 5 < gb
    end
    t = Tasks.new
    ch = t.copy(0, [:ddr_constant, 0], t.l1(sc), nb * F32)
    t.load(:d_dpu, dpu)
    t.wait(*ch)
    (m / rows).times do |r|
      ch = t.copy(0, [:ddr_input, r * sc], t.l1(0), sc)
      t.load(:d_ifd_1, [dim(0, nb * 4, PW), nest(nb * 4, 1, rows, 0)]) if r.zero?
      t.wait(ch[0])
      dims = (1...m / rows).map { |i| dim(i * out, (i + 1) * out, PW) }
      t.load(:d_odr, [dims[0], loop1(out), *dims[1..]]) if r.zero?
      t.wait(ch[1])
      t.linear(:d_ifd_0, 0, sc)
      bypass(t)
      t.defb(:d_ifd_1, sc, nb * F32, 0, 1, 1)
      t.cmd(:d_dpu, :loop_only, loop_start: 0, loop_len: dpu.size, loop_iter: rows * g)
      if r.zero? then t.linear(:d_odr, o, out * PW, produce: [:sw])
      else t.defb(:d_odr, o, m * g * F16, r == 1 ? 0 : r, 1, 1, produce: [:sw])
      end
      t.done(:d_odr)
    end
    t.wait(*t.copy(0, t.l1(o), [:ddr_output, 0], m * g * F16))
    Kernel.new(t.list, o + m * g * F16, { ddr_input: m * nb * F16, ddr_output: m * g * F16, ddr_constant: nb * F32 })
  end

  # ---- norm, add, norm, quantize (layer_kernels.nq_source)

  # 1 / H and EPS, EPS, ROUND, 254, 127, 1 / 127, -1, (-0.5, 1.5), the 1 / sqrt table: a pair is two rows, one instruction
  NQ_INIT = [op1(1, 64, 18), op1(0, 69, 18), op1(0, 34, 18), op1(0, 33, 18), op1(0, 68, 18), op1(0, 67, 18), op1(0, 32, 18),
             op1(1, 65, 18), op1(0, 64, 18), op1(0, 65, 18), op1(0, 66, 18)].freeze
  NQ_KC = 13 # rows of constants before sy, g1, g2
  MEAN, NEWTON = DpuAsm::Pair.new(64), DpuAsm::Pair.new(65)

  # y [P, M, NB] (its parts summed), h [M, NB] fp16 -> x = h + rms(y sy) g1, q = rms(x) g2's int8 parts, sx; rows of `m`
  # declared, `mc` taken, in `chunks` through two sets of buffers
  def nq(m, nb, parts, mc, chunks)
    raise ArgumentError, "#{mc} rows in #{chunks} chunks" unless mc % chunks == 0 && chunks.even?
    rows = mc / chunks
    yrow = nb * F16
    input = (parts + 1) * rows * yrow
    consts = (NQ_KC + 3 * nb) * F32
    # L1: yh_a, the constants, yh_b, x_a, the staged rows, q_a, sx_a, x_b, q_b, sx_b
    words = 3 * nb + 1 # a staged row: x, hi, lo, sx as fp32
    end_ = 0
    at = {}
    { yh0: input, sc: consts, yh1: input, x0: rows * yrow, st: rows * words * F32, q0: rows * yrow, sx0: rows * F32,
      x1: rows * yrow, q1: rows * yrow, sx1: rows * F32 }.each { |k, n| at[k] = end_; end_ += n }
    row = nq_row(nb, parts)
    casts = { q: [0, 2 * nb, nb], x: [1, nb, 0], sx: [2, 1, 3 * nb] } # the output's type, vectors a row, the first one's place
    dpu = NQ_INIT + row + casts.values.map { |ty, _, _| op1(0, 16 + ty, 2) }
    t = Tasks.new
    t.copy(0, [:ddr_constant, 0], t.l1(at[:sc]), consts)
    t.load(:d_dpu, dpu)
    t.wait(0)
    fetch = lambda do |c|
      t.copy_halves(2, Array.new(parts + 1) do |p|
        [[:ddr_input, (p * m + c * rows) * yrow], t.l1(at[:"yh#{c % 2}"] + p * rows * yrow), rows * yrow]
      end)
    end
    store = lambda do |k, c|
      from = t.l1(at[:"#{k}#{c % 2}"])
      to = [:ddr_output, (%i[x q sx].index(k) * m + c * rows) * yrow]
      k == :sx ? t.copy(0, from, to, F32, rows, F32, yrow) : t.copy(0, from, to, rows * yrow)
    end
    fetch.(0)
    t.load(:d_ifd_0, [dim(0, rows, yrow), dim(0, parts + 1, rows * yrow), dim(0, 2 * nb, PW), loop1(rows), loop1(parts + 1),
                      loop1(2 * nb)] +
      casts.values.flat_map do |_, n, first|
        [dim(first, first + (rows - 1) * words + 1, F32), dim(0, 4 * n, PW), nest(1, 0, rows, words), loop1(4 * n)]
      end)
    t.wait(2)
    t.load(:d_ifd_1, [dim(NQ_KC * 4, (NQ_KC + 3 * nb) * 4, PW), nest(12 * nb, 1, rows, 0)])
    t.wait(3)
    chunks.times do |c|
      fetch.(c + 1) if c + 1 < chunks
      out = store.(:x, c - 1) if c > 0
      t.defb(:d_ifd_0, at[:"yh#{c % 2}"], input, 0, 3, 3)
      bypass(t)
      t.linear(:d_ifd_1, at[:sc], NQ_KC * F32)
      t.defb(:d_ifd_1, at[:sc], consts, 0, 1, 1)
      t.cmd(:d_dpu, :standard, init_start: 0, init_len: NQ_INIT.size, loop_start: NQ_INIT.size, loop_len: row.size, loop_iter: rows)
      t.linear(:d_odr, at[:st], rows * words * F32, produce: [c > 0 ? :sw : :d_ifd_0])
      if c > 0
        t.done(:d_odr)
        t.wait(*out)
        out = store.(:q, c - 1)
      end
      casts.each_with_index do |(k, (ty, n, _)), i|
        t.defb(:d_ifd_0, at[:st], rows * words * F32, 6 + 4 * i, 8 + 4 * i, 2, consume: c.zero? && i.zero? ? [:d_odr] : [])
        bypass(t)
        t.cmd(:d_dpu, :loop_only, loop_start: NQ_INIT.size + row.size + i, loop_len: 1, loop_iter: rows * n)
        t.linear(:d_odr, at[:"#{k}#{c % 2}"], rows * n * [64, F16, F32][ty], produce: [:sw])
        t.done(:d_odr)
      end
      t.wait(*out) if c > 0
      t.wait(*store.(:sx, c - 1)) if c > 0
      t.wait(2, 3) if c + 1 < chunks
    end
    %i[x q sx].each { |k| t.wait(*store.(k, chunks - 1)) }
    Kernel.new(t.list, end_, { ddr_input: (parts + 1) * m * yrow, ddr_output: 3 * m * yrow, ddr_constant: consts })
  end

  # One row's DPU program: the operations (their rounding included: which multiply-adds round once) are alto's.
  def nq_row(nb, parts)
    a = DpuAsm.new({ neg: 32, k254: 33, round: 34, k127: 68, inv127: 67, unused: 69, lut0: 64, lut1: 65, lut2: 66 })
    mean = ->(s) { a.madd(a.add_reduce(s), MEAN) } # sum / H + EPS
    rsqrt = lambda do |x| # the chained table, then y (1.5 - 0.5 x y^2) four times
      y = a.add(a.add(a.lut(x, :lut0), a.lut(x, :lut1)), a.lut(x, :lut2))
      4.times { y = a.mul(y, a.madd(a.mul(a.mul(y, y), x), NEWTON)) }
      y
    end
    # sum of squares: s = v0 v0 + (v1 v1), then v v + s
    squares = Class.new do
      define_method(:add) do |v|
        if @s then @s = a.fma(v, v, @s)
        elsif @first then @s = a.fma(@first, @first, a.mul(v, v))
        else @first = v
        end
      end
      attr_reader :s
    end
    s = squares.new
    sum = parts > 1 ? Array.new(nb) { a.mov(:in0_f16) } : nil
    (parts - 1).times { nb.times { |k| sum[k] = a.add(sum[k], :in0_f16) } }
    v = Array.new(nb) do |k|
      x = a.mul(sum ? sum[k] : :in0_f16, :in1_f32)
      s.add(x)
      x
    end
    u = rsqrt.(mean.(s.s))
    s = squares.new
    x = v.map do |e|
      w = a.fma(a.mul(e, u), :in1_f32, :in0_f16)
      a.push(:out_f32, w)
      s.add(w)
      w
    end
    r = mean.(s.s)
    z = x.map { |e| a.mul(e, :in1_f32) }
    u = rsqrt.(r) # 1 / rms(x)
    top = nil
    z.each do |e|
      m = a.max(e, a.mul(e, :neg))
      top = top ? a.max(top, m) : m
    end
    top = a.max_reduce(top)
    sx = a.mul(a.mul(top, :inv127), u)
    k = rsqrt.(top)
    k = a.mul(a.mul(k, k), :k127) # 127 / max |z|
    rest = z.map do |e|
      e = a.mul(e, k)
      hi = a.sub(a.add(e, :round), :round)
      a.push(:out_f32, hi)
      a.sub(e, hi)
    end
    rest.each { |e| a.push_op(:sub, :out_f32, a.fma(e, :k254, :round), :round) }
    a.push(:out_f32, sx, last: true)
    a.finish
  end
end
