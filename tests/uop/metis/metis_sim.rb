# frozen_string_literal: true
# An interpreter for an AI core's task stream (targets/metis_tasks.rb), with the hardware's rules as measured on the card, for tests
# without one. It is strict where the hardware is silent: a stream's leftovers, two registers of the DPU's wide file in one
# instruction and reading what a DMA has not delivered yet are errors. A step queued behind one that still runs is computed as late as it
# can be, when its own last write is waited for, the IMC filled as early as it can be: what is overwritten too soon gives wrong outputs.
require_relative "../../../scripts/uopgen/targets/metis_stream"

class MetisSim
  M = UopGen::MetisGen
  F16 = lambda do |bits| # a half's value
    e = bits >> 10 & 31
    f = bits & 1023
    (bits[15] == 1 ? -1.0 : 1.0) * (e.zero? ? f * 2.0**-24 : (1024 + f) * 2.0**(e - 25))
  end

  # x (exact at 11 significant bits, as every float18) as a half's bits
  def self.f16_bits(x)
    return 0 if x.zero?
    m, e = Math.frexp(x.abs)
    raise "#{x} is not a normal half" unless e.between?(-13, 16)
    v = (m * 2048).to_i
    raise "#{x} has more than 11 bits" unless v == m * 2048
    (x.negative? ? 0x8000 : 0) | (e + 14) << 10 | (v - 1024)
  end

  # neighbours first, as the DPU's adder tree
  def self.tree(list)
    list = list.each_slice(2).map { |x, y| M.rf18(x + y) } while list.size > 1
    list[0]
  end

  def self.lut(table, x)
    i = table[0, 16].count { |d| M.rf18(d) <= x }
    i < 16 ? M.rf18(M.rf18(x * M.rf18(table[16 + i])) + M.rf18(table[32 + i])) : 0.0
  end

  def initialize(kernel, input, consts, l2 = "")
    @kernel = kernel
    @mem = { l2_constant: l2, ddr_input: input, ddr_constant: consts, ddr_output: "\0".b * kernel.sizes[:ddr_output], l1: "\0".b * kernel.l1 }
    @code = Hash.new { |h, k| h[k] = [] }
    @coming = {} # channel -> transfers under way
    @steps = [new_queue] # queued behind one another
    @fills = new_queue
    @imc = {}
  end

  def run
    @kernel.tasks.each do |t|
      case t[:type]
      when :instruction then @code[t[:target]][t[:offset], t[:payload].size] = t[:payload]
      when :start_dma
        raise "channel #{t[:ch]} is busy" if @coming[t[:ch]]
        @coming[t[:ch]] = t[:transfers].map { |src, dst, n| [read(src[0], src[1], n), dst] }
      when :poll_dma then @coming.delete(t[:ch]).each { |data, (pool, at)| write(pool, at, data) }
      when :command then queue(t)
      when :token then flush(t[:targets])
      end
    end
    raise "left: #{@steps}, #{@fills}, channels #{@coming.keys}" unless [*@steps, @fills].all? { |q| q.values.all?(&:empty?) } && @coming.empty?
    @mem[:ddr_output]
  end

  private

  def new_queue = Hash.new { |h, k| h[k] = [] }

  FILL = %i[m_ifd_w m_mvmprg].freeze
  READERS = %i[m_ifd_0 d_ifd_0 d_ifd_1].freeze

  # A command goes to the last step. What reads L1 after a step's last write has to wait for that with a token.
  def queue(t)
    return @fills[t[:target]] << t if FILL.include?(t[:target])
    waits = t[:consume] & %i[m_odr d_odr]
    if READERS.include?(t[:target]) && @steps[-1][t[:target]].empty? | waits.any?
      odr = @steps[-1].values_at(:m_odr, :d_odr).flatten[-1]
      if odr # the first reader of a new step
        @before = odr
        @steps << new_queue
      end
      raise "#{t[:target]} does not wait for the step before" if @before && @steps.size > 1 && waits != [@before[:target]]
      raise "#{t[:target]} waits for a token nobody gives" if waits.any? && !(@before && @before[:produce].include?(t[:target]))
    end
    @steps[-1][t[:target]] << t
  end

  def read(pool, at, n)
    raise "#{pool}: #{n} bytes at #{at} of #{@mem[pool].bytesize}" if at.negative? || at + n > @mem[pool].bytesize
    clash(pool, at, n, "read")
    @mem[pool].byteslice(at, n)
  end

  def write(pool, at, data)
    raise "#{pool}: #{data.bytesize} bytes at #{at} of #{@mem[pool].bytesize}" if at.negative? || at + data.bytesize > @mem[pool].bytesize
    clash(pool, at, data.bytesize, "written")
    @mem[pool][at, data.bytesize] = data
  end

  def clash(pool, at, n, what)
    @coming.each_value do |list|
      list.each { |data, (p, a)| raise "#{pool} #{at} #{what} while a DMA writes it" if p == pool && a < at + n && at < a + data.bytesize }
    end
  end

  # What fills the IMC, and the step the core waits for.
  def flush(targets)
    @queue = @fills
    weights = @queue[:m_ifd_w].flat_map { |c| words(:m_ifd_w, c) }
    @queue.delete(:m_ifd_w)
    drain(:m_mvmprg) do |c|
      raise "IMC tiles" if c[:a_s] > 3 || c[:a_u_pw] + c[:wb_u_pw] > 7 || c[:a_t_pw] + c[:wb_t_pw] > 7
      64.times do |lane_row|
        (c[:wb_u_pw] + 1).times do |u|
          next if lane_row.positive?
          lines = Array.new(64) { Array.new(c[:wb_t_pw] + 1) { weights.shift.unpack("c*") } }
          (c[:wb_t_pw] + 1).times { |t| @imc[[c[:a_s], c[:a_u_pw] + u, c[:a_t_pw] + t]] = lines.map { |l| l[t] }.transpose }
        end
      end
    end
    raise "weights left" unless weights.empty?
    @queue = @steps.shift
    @steps << new_queue if @steps.empty?
    raise "waits for #{targets}, not the next step" if targets.any? { |o| @queue[o].empty? }
    datapath("m") unless @queue[:m_odr].empty?
    datapath("d") unless @queue[:d_odr].empty?
  end

  def drain(target)
    list = @queue.delete(target) || []
    list.each { |c| yield c }
  end

  def words(target, c)
    out = []
    addresses(target, c) { |at| out << (at ? read(:l1, at, 64) : [c[:pad_val]].pack("c") * 64) }
    raise "a read does not transpose" unless (c[:vtrsp_mode] || 0).zero?
    out
  end

  # Yields each word's address in L1, nil outside a dim. The last dim is not checked.
  def addresses(target, c)
    base = c[:mem_baseaddr][1]
    return c[:length].times { |i| yield base + i * 64 } if c[:format] == :linear
    raise "#{c[:num_dim]} dims" if c[:num_dim] > 4 || c[:vect_dim] != c[:num_dim] - 1
    dims = @code[target][c[:dim_def_ptr], c[:num_dim]]
    loops = @code[target][c[:loop_def_ptr], c[:num_dim]]
    counts = loops.map { |l| l[:outer_length] } + loops.map { |l| l[:inner_length] }
    counts.reduce(:*).times do |i|
      at = counts.reverse.map { |n| i, r = i.divmod(n); r }.reverse
      idx = dims.each_index.map { |d| dims[d][:dim_offset] + at[d] * loops[d][:outer_stride] + at[d + dims.size] * loops[d][:inner_stride] }
      inside = idx[..-2].each_with_index.all? { |v, d| v >= 0 && v < dims[d][:dim_width] }
      yield inside ? base + idx.each_with_index.sum { |v, d| v * dims[d][:mem_stride] } : nil
    end
  end

  def datapath(k)
    input = @queue[:"#{k}_ifd_0"].flat_map { |c| words(:"#{k}_ifd_0", c) }
    @queue.delete(:"#{k}_ifd_0")
    @queue.delete(:d_dwpu) if k == "d"
    vectors = k == "m" ? multiply(input) : input.map { |w| w.unpack("c*") }
    sums = reduce(:"#{k}_iau", vectors)
    side = @queue[:"#{k}_ifd_1"].flat_map { |c| words(:"#{k}_ifd_1", c) }
    @queue.delete(:"#{k}_ifd_1")
    out = compute(:"#{k}_dpu", sums, side)
    drain(:"#{k}_odr") do |c|
      out = out.each_slice(64).flat_map { |b| b.map(&:bytes).transpose.map { |l| l.pack("C*") } } if c[:vtrsp_mode] == 1 # 64 words by 64 bytes
      addresses(:"#{k}_odr", c) { |at| (w = out.shift || raise("no output")) && at && write(:l1, at, w) }
    end
    raise "left in the datapath: #{[sums, side, out].map(&:size)}" unless [sums, side, out].all?(&:empty?)
  end

  def multiply(input)
    out = []
    drain(:m_mvmexe) do |c|
      tiles = @code[:m_mvmexe][c[:loop_start], c[:loop_len]]
      c[:loop_iter].times do
        tiles.each do |e|
          x = input.shift(e[:wb_u_pw] + 1).map { |w| w.unpack("c*") }
          (0..e[:wb_t_pw]).each do |t|
            rows = x.each_index.map { |u| @imc.fetch([e[:a_s], e[:a_u_pw] + u, e[:a_t_pw] + t]) }
            out << Array.new(64) { |o| x.each_index.sum { |u| dot(x[u], rows[u][o]) } }
          end
        end
      end
    end
    raise "input left" unless input.empty?
    out
  end

  def dot(x, w)
    s = 0
    i = 0
    while i < 64
      s += x[i] * w[i]
      i += 1
    end
    s
  end

  def reduce(target, input)
    out = []
    reg = Array.new(8)
    drain(target) do |c|
      next out.concat(input.shift(input.size)) if c[:format] == :bypass
      code = @code[target][c[:loop_start], c[:loop_len]]
      c[:loop_iter].times do
        code.each do |i|
          x = i[:src0] == 10 ? input.shift : reg[i[:src0]]
          y = i[:src1] == 10 && i[:opcode] != 1 ? input.shift : reg[i[:src1]]
          v = case i[:opcode]
              when 1 then x
              when 2 then x.zip(y).map(&:max)
              when 4 then x.zip(y).map(&:sum)
              else raise "IAU opcode #{i[:opcode]}"
              end
          i[:dst] < 8 ? reg[i[:dst]] = v : out << v
        end
      end
    end
    raise "#{target}: input left" unless input.empty?
    out
  end

  def compute(target, sums, side)
    out = []
    drain(target) do |c|
      reg = {}
      step = lambda do |i|
        raise "two registers of the wide file: #{i}" unless DpuAsm.readable?(i)
        src = i.values_at(:src0, :src1, :src2).compact.map do |s|
          case s
          when 0 then sums.shift.map { |v| M.rf18(v) }
          when 1 then (sums.shift + sums.shift).pack("c*").unpack("S<*").map(&F16)
          when 17 then (side.shift + side.shift).unpack("S<*").map(&F16)
          when 18 then Array.new(4) { side.shift }.join.unpack("e*").map { |v| M.rf18(v) }
          else reg.fetch(s)
          end
        end
        v = apply(DpuAsm::OPS.key([i[:opcode], src.size]), src)
        case i[:dst]
        when 0, 16 then out << v.map { |x| M.rint(x).clamp(-128, 127) }.pack("c*")
        when 1, 17 then out.concat(v.map { |x| MetisSim.f16_bits(x) }.pack("S<*").scan(/.{64}/mn))
        when 2, 18 then out.concat(v.pack("e*").scan(/.{64}/mn))
        else reg[i[:dst]] = v
        end
      end
      @code[target][c[:init_start], c[:init_len]].each(&step) if c[:format] == :standard
      body = @code[target][c[:loop_start], c[:loop_len]]
      raise "the last write is not marked" unless body[-1][:dst].between?(16, 18)
      c[:loop_iter].times { body.each(&step) }
    end
    out
  end

  def apply(op, src)
    a, b, c = src
    case op
    when :mov then a
    when :lut then a.map { |x| MetisSim.lut(b, x) }
    when :mul then a.zip(b).map { |x, y| M.rf18(x * y) }
    when :add then a.zip(b).map { |x, y| M.rf18(x + y) }
    when :sub then a.zip(b).map { |x, y| M.rf18(x - y) }
    when :max_reduce then [a.max] * 64
    when :add_reduce then [MetisSim.tree(a)] * 64
    when :max then a.zip(b).map(&:max)
    when :min then a.zip(b).map(&:min)
    when :fma then a.zip(b, c).map { |x, y, z| M.rf18(M.rf18(x * y) + z) }
    else raise "DPU #{op}"
    end
  end
end

# The lowered IR evaluated tensor by tensor, on one image: { name => channels x h x w values }, as stored.
class MetisReference
  M = UopGen::MetisGen

  # x: the device's input words, [h][w][channel]
  def initialize(ir, input)
    @ir = ir
    @acts = { ir.ops[0].name => input }
    ir.ops[1..].each { |op| @acts[op.name] = eval_op(op, *op.srcs.map { |s| @acts.fetch(s) }) }
  end

  def [](name) = @acts.fetch(name)

  private

  def eval_op(op, x, y = nil, *rest)
    a = op.a
    t = @ir.t[op.name]
    grid = ->(&f) { Array.new(t.h) { |i| Array.new(t.w) { |j| f.(i, j) } } }
    case op.kind
    when "conv", "convres" then conv(op, x, y, t)
    when "convT"
      s = a["stride"]
      co, ci, kk, = a["w"].shape
      grid.() do |i, j|
        dy, dx = i % s, j % s
        chain(a, Array.new(co) { |o| (0...ci).sum { |c| x[i / s][j / s][c] * a["w"].data[((o * ci + c) * kk + dy) * kk + dx] } },
              ->(o) { a["b"].data[(o * kk + dy) * kk + dx] })
      end
    when "maxpool"
      grid.() do |i, j|
        cells = a["k"].times.to_a.product(a["k"].times.to_a).map { |v, u| [i * a["s"] - a["p"] + v, j * a["s"] - a["p"] + u] }
        cells = cells.select { |v, u| v.between?(0, x.size - 1) && u.between?(0, x[0].size - 1) }
        Array.new(t.c) { |c| cells.map { |v, u| x[v][u][c] }.max }
      end
    when "add" then grid.() { |i, j| x[i][j].zip(y[i][j]).map { |p, q| int8(M.rf18(M.rf18(p) + M.rf18(q))) } }
    when "qadd"
      ka, kb, c = a.values_at("ka", "kb", "c").map { |v| M.rf18(M.f32(v)) }
      raise "qadd: a relu" if a["relu"]
      # the DPU scales the operand it reads as a float first
      pq = @ir.t[op.srcs[0]].dtype == "int8" ? [x, ka, y, kb] : [y, kb, x, ka]
      grid.() { |i, j| pq[0][i][j].zip(pq[2][i][j]).map { |p, q| int8(M.rf18(M.rf18(p * pq[1]) + M.rf18(M.rf18(q * pq[3]) + c))) } }
    when "mul"
      k = M.rf18(M.f32(a["scale"]))
      grid.() { |i, j| x[i][j].zip(y[y.size == 1 ? 0 : i][y[0].size == 1 ? 0 : j]).map { |p, q| int8(M.rf18(M.rf18(p * q.to_f) * k)) } }
    when "qmul"
      k, kz, za, zo = [a["scale"], -a["zb"] * a["scale"], -a["za"], a["zo"]].map { |v| M.rf18(M.f32(v)) }
      grid.() do |i, j|
        x[i][j].zip(y[y.size == 1 ? 0 : i][y[0].size == 1 ? 0 : j]).map do |p, q|
          g = M.rf18(M.rf18(q * k) + kz)
          int8(M.rf18(M.rf18(p * g) + M.rf18(M.rf18(g * za) + zo)))
        end
      end
    when "gap" then [[Array.new(t.c) { |c| M.rf18(M.rf18(x.sum { |r| r.sum { |p| p[c] } }) * M.rf18(1.0 / a["area"])) }]]
    when "concat" then grid.() { |i, j| [x, y, *rest].compact.flat_map { |v| v[i][j] } }
    when "upsample" then grid.() { |i, j| x[i / a["scale"]][j / a["scale"]] }
    when "slice" then x # the source's storage; its cmap names the channels
    when "dilate"
      grid.() do |i, j|
        v, q = (i - a["lo"]).divmod(a["s"])
        u, r = (j - a["lo"]).divmod(a["s"])
        q.zero? && r.zero? && v.between?(0, x.size - 1) && u.between?(0, x[0].size - 1) ? x[v][u] : [a["fill"]] * t.c
      end
    when "edgepad" then grid.() { |i, j| x[(i - 1).clamp(0, x.size - 1)][(j - 1).clamp(0, x[0].size - 1)] }
    when "rsup"
      s = a["s"]
      grid.() do |i, j|
        w = a["w"].data[(i % s * s + j % s) * 9, 9]
        Array.new(t.c) { |c| int8(M.rf18(M.rf18(9.times.sum { |k| w[k] * x[i / s + k / 3][j / s + k % 3][c] }) * M.rf18(a["m"]))) }
      end
    when "attn"
      q, k, v = [x, y, rest[0]].map { |m| m.flatten(1) }
      heads = a["heads"]
      rows = q.map { |row| heads.times.flat_map { |h| attend(a, *[row, k, v].zip([q, k, v]).map { |m, o| part(m, h, o[0].size / heads) }) } }
      rows.each_slice(t.w).to_a
    when "resize" # its columns to int8, then its rows
      blend = ->(line, taps) { taps.map { |w| line[0].each_index.map { |c| int8(M.rf18(M.rf18(w.sum { |i, v| v * line[i][c] }) * M.rf18(1 / 127.0))) } } }
      wide = x.map { |row| blend.(row, M::Lower.resize_matrix(row.size, t.w, a["align"])) }
      wide.transpose.map { |column| blend.(column, M::Lower.resize_matrix(x.size, t.h, a["align"])) }.transpose
    else raise op.kind
    end
  end

  def part(m, h, n) = m[0].is_a?(Array) ? m.map { |row| row[h * n, n] } : m[h * n, n]

  # A query's output: nn.py's sdpa_np.
  def attend(a, q, k, v)
    r = M.method(:rf18)
    chain = ->(luts, x) { r.(MetisSim.lut(luts[0].table.data, x) + MetisSim.lut(luts[1].table.data, x)) }
    scores = k.map { |key| r.(r.(key.zip(q).sum { |i, j| i * j }) * r.(a["scale"])) }
    scores += [-127.0] * (-scores.size % 64)
    top = scores.max
    e = scores.map { |s| chain.(a["exp_l"], r.(top - s)) }
    sum = MetisSim.tree(e.each_slice(64).reduce { |s, w| s.zip(w).map { |i, j| r.(i + j) } })
    inv = chain.(a["_inv_l"], sum)
    inv = r.(inv * r.(2.0 - r.(sum * inv)))
    p = e.map { |i| int8(r.(i * 127.0)) }
    Array.new(v[0].size) do |c|
      o = r.(r.(r.(v.each_index.sum { |i| p[i] * v[i][c] }) * r.(1 / 127.0)) * inv)
      int8(r.(o * r.(a["out_scale"].is_a?(M::ND) ? a["out_scale"].data[c] : a["out_scale"])))
    end
  end

  def conv(op, x, res, t)
    a = op.a
    co, ci, kh, kw = a["w"].shape
    w = a["w"].data
    s, p = a["stride"], a["pad"]
    # an output's nonzero weights: [row, column, channel, weight]
    taps = Array.new(co) do |o|
      base = a["groups"] > 1 ? o / (co / a["groups"]) * ci : 0
      ci.times.flat_map { |c| (kh * kw).times.map { |k| [k / kw, k % kw, base + c, w[(o * ci + c) * kh * kw + k]] } }.reject { |q| q[3].zero? }
    end
    Array.new(t.h) do |i|
      Array.new(t.w) do |j|
        acc = taps.each_with_index.map do |list, o|
          v = list.sum do |r, q, c, k|
            y = i * s - p + r
            z = j * s - p + q
            k * (y.between?(0, x.size - 1) && z.between?(0, x[0].size - 1) ? x[y][z][c] : a["pad_val"])
          end
          v += (0...a["kparts"].shape[0]).sum { |n| a["kparts"][n, o] } * res[i][j][o] if op.kind == "convres"
          v -= 128 * a["rows"].data[o] if a["rows"]
          v
        end
        chain(a, acc, a["b"] && ->(o) { a["b"].data[o] })
      end
    end
  end

  def chain(a, acc, b)
    acc.each_with_index.map do |v, o|
      v = M.rf18(M.rf18(v) * M.rf18(a["m"].data[o]))
      v = M.rf18(v + M.rf18(b.(o))) if b
      v = [v, 0.0].max if M::Lower.truthy(a["relu"])
      v = [v, M.rf18(M.f32(a["clip_hi"]))].min if a["clip_hi"]
      v = MetisSim.lut(a["lut"].table.data, v) if a["lut"]
      v = M.rf18(v * M.rf18(a["post"].data[o])) if a["post"]
      a["out"] == "int8" || a["out"] == "uint8" ? int8(v) : v
    end
  end

  def int8(v) = M.rint(v).clamp(-128, 127)
end

# The program for ir on bb random images, and its outputs against the IR's (with the test's own check and RNG).
def run(ir, what, bb, half = 1, l2: 0)
  em = M::StreamEmitter.new(ir, bb, { "b28" => half })
  kernel = em.build(bb, half, l2:)
  pools = KernelC.pools(kernel).to_h { |p| [p, p == :l1 ? MetisTasks::L1_TOP - kernel.l1 : nil] }
  packed, = MetisTasks.pack(kernel.tasks, pools)
  check(MetisTasks.unpack(packed, pools).size == kernel.tasks.size, "#{what}: the packed stream")
  h, w, cb = em.xs
  images = Array.new(bb) { Array.new(h * w * cb * 64) { RNG.rand(-100..100) } }
  out = MetisSim.new(kernel, images.flatten.pack("c*"), em.consts, em.l2).run
  model = em.model(kernel)
  stem = ir.ops[0].a["layout"] == "stem"
  images.each_with_index do |data, n|
    px = stem ? 4 : cb * 64
    ref = MetisReference.new(ir, data.each_slice(px).each_slice(stem ? w * 16 : w).to_a)
    ir.outputs.zip(model[:outputs]) do |name, o|
      size = o[:size] / bb
      raw = out.byteslice(o[:offset] + n * size, size)
      got = case o[:dtype]
            when "int8" then raw.unpack("c*")
            when "float16" then raw.unpack("S<*").map(&MetisSim::F16)
            else raw.unpack("e*")
            end
      want = ref[name].flatten
      bad = got.zip(want).index { |a, b| a != b }
      check(got.size == want.size && bad.nil?, "#{what}: #{name} of image #{n} at #{bad}: #{got[bad || 0]}, not #{want[bad || 0]}")
      check(want.uniq.size > 8, "#{what}: #{name} is almost constant")
    end
  end
  em
end
