# frozen_string_literal: true
# The Metis core's task stream (Voyager SDK 1.9, "omega") without the SDK's Python: tasks as Ruby hashes <-> the 64-bit words
# the core's task handler runs, and the C file axkernelcc compiles around them.
#
# Task framing, module ids and the command header are the C headers' (omega/include/kernsup_aicore: task_handler.h, module.h);
# the bits of each command's and instruction's fields were found by packing single tasks with the SDK, one field set at a time.
# A task:
#   { type: :start_dma, ch: 0, transfers: [[src, dst, size], ..] }    { type: :poll_dma, ch: 0 }
#   { type: :command, target: :m_odr, format: :linear, produce: [:sw], consume: [], <the format's fields> }
#   { type: :instruction, target: :m_dpu, offset: 0, payload: [{ format: :two_input_op, opcode: 4, .. }, ..] }
#   { type: :token, mode: :consume, targets: [:m_odr] }
# An address is [pool, offset]; a pool with a fixed address (L1) is written as that address, another as its index, which the
# task handler looks up (the kernel's arguments).
module MetisTasks
  module_function

  TYPES = %i[command instruction token polling start_dma poll_dma].freeze
  MODULES = %i[d_ifd_0 d_ifd_1 d_odr d_dpu d_iau d_dwpu m_ifd_0 m_ifd_1 m_ifd_w m_odr m_iau m_dpu m_mvmexe m_mvmprg].freeze
  L1_TOP = 0x18400000 # a core's L1 ends here; each core sees its own at 0x18000000
  L1_SIZE = 4 << 20
  # A core's program: its tasks, its L1 bytes (they end at L1_TOP) and its DDR arguments' bytes { ddr_input:, ddr_output:,
  # ddr_constant: }
  Kernel = Struct.new(:tasks, :l1, :sizes)
  CHUNK = 16_384 # bytes the task handler reads at a time

  ifd = { mem_baseaddr: [0, 40] }
  defb = ifd.merge(pad_val: [40, 8], mask_start: [48, 8], mask_end: [56, 8], mem_offset: [64, 32], ring_buf_size: [96, 32],
                   dim_def_ptr: [128, 8], loop_def_ptr: [136, 8], num_dim: [144, 8], vect_dim: [152, 2],
                   vtrsp_mode: [154, 2], pad_mode: [156, 1], mem_bsize: [160, 32])
  loops = { loop_start: [0, 8], loop_len: [8, 8], loop_iter: [32, 32] }
  dwpu = { init_iter: [0, 8], outer_iter: [8, 16], init_start: [24, 10], outer_offset: [34, 10], inner0_offset: [44, 10],
           inner1_offset: [54, 10], inner0_iter: [64, 8], inner1_iter: [72, 8], w_offset: [80, 6], init_len: [88, 10],
           outer_len: [98, 10], inner0_len: [108, 10], inner1_len: [118, 10] }
  # module kind -> format -> [code, payload words, { field: [bit, width] }]
  COMMANDS = {
    ifd: { def_based: [0, 3, defb], linear: [1, 1, ifd.merge(compression: [40, 1], length: [48, 16])],
           offset_def_based: [3, 4, defb.merge(dim_offset_a: [192, 16], dim_offset_b: [208, 16], dim_offset_c: [224, 16],
                                               dim_offset_d: [240, 16])] },
    dpu: { standard: [0, 2, { init_start: [0, 16], init_len: [16, 16], loop_start: [64, 16], loop_len: [80, 16],
                              loop_iter: [96, 32] }],
           bypass: [1, 0, {}], loop_only: [2, 1, { loop_start: [0, 16], loop_len: [16, 16], loop_iter: [32, 32] }] },
    iau: { standard: [0, 1, loops], bypass: [1, 0, {}] },
    mvmexe: { standard: [0, 1, { loop_start: [8, 8], loop_len: [16, 8], loop_iter: [32, 32] }], bypass: [1, 0, {}] },
    mvmprg: { standard: [0, 1, { a_s: [8, 8], a_u_pw: [16, 8], a_t_pw: [24, 8], wb_u_pw: [32, 8], wb_t_pw: [40, 8] }] },
    dwpu: { bypass: [1, 0, {}], all_channels: [4, 2, dwpu] }
  }.freeze
  # module kind -> [bits an instruction, { format: { field: [bit, width] } }]
  op = { opcode: [0, 4], dst: [4, 7], src0: [11, 7] }
  INSTRUCTIONS = {
    ifd: [64, { dim_def: { dim_offset: [0, 16], dim_width: [16, 16], mem_stride: [32, 32] },
                loop_def: { inner_length: [0, 16], inner_stride: [16, 8], outer_length: [32, 16], outer_stride: [48, 8] } }],
    dpu: [32, { one_input_op: op, rfs_move_op: op.merge(rfs: [18, 1]), two_input_op: op.merge(src1: [18, 7]),
                three_input_op: op.merge(src1: [18, 7], src2: [25, 7]) }],
    iau: [16, { op: { opcode: [0, 3], rfs: [3, 1], dst: [4, 4], src0: [8, 4], src1: [12, 4] } }],
    mvmexe: [16, { op: { a_s: [0, 2], a_u_pw: [2, 3], a_t_pw: [5, 3], wb_u_pw: [8, 3], wb_t_pw: [11, 3] } }],
    dwpu: [128, {}] # (raw)
  }.freeze
  # The bits of a command's 16 produce (or consume) tokens: the software's, then the module's partners in this order. An
  # IFD / ODR has the other IFDs and ODRs, the IMC's programming and execution have each other.
  FEEDERS = %i[m_ifd_0 m_ifd_1 m_ifd_w m_odr d_ifd_0 d_ifd_1 d_odr].freeze
  TOKENS = MODULES.to_h do |m|
    partners = FEEDERS.include?(m) ? FEEDERS - [m] : { m_mvmexe: [:m_mvmprg], m_mvmprg: [:m_mvmexe] }.fetch(m, [])
    [m, [:sw, *partners].each_with_index.to_h]
  end.freeze

  def kind(target) = target.to_s[/ifd|odr|dpu|iau|mvmexe|mvmprg|dwpu/].then { |k| k == "odr" ? :ifd : target == :d_dwpu ? :dwpu : k.to_sym }

  def put(fields, values, what)
    values.reduce(0) do |x, (k, v)|
      at, width = fields.fetch(k) { raise ArgumentError, "#{what}: no field #{k}" }
      v = v ? 1 : 0 if v == true || v == false
      raise RangeError, "#{what}: #{k} = #{v} does not fit #{width} bits" unless v >= -(1 << (width - 1)) && v < 1 << width
      x | (v & ((1 << width) - 1)) << at
    end
  end

  # pools: { name => address or nil }, in the C file's order
  def address(a, pools)
    pool, offset = a
    fixed = pools.fetch(pool)
    raise RangeError, "address #{a}" unless offset.between?(0, (1 << 40) - 1)
    fixed ? fixed + offset : offset | pools.keys.index(pool) << 48 | 1 << 56
  end

  def split(x, n) = Array.new(n) { |i| x >> (64 * i) & 0xffff_ffff_ffff_ffff }

  def words(t, pools)
    body =
      case t[:type]
      when :start_dma
        raise ArgumentError, "#{t[:transfers].size} transfers in one task" unless t[:transfers].size.between?(1, 32)
        [t[:ch] | t[:transfers].size << 32] + t[:transfers].flat_map { |s, d, n| [address(s, pools), address(d, pools), n] }
      when :poll_dma then [t[:ch]]
      when :token
        x = t[:mode] == :consume ? 1 : 0
        t[:targets].each { |m| x += 1 << (16 + 8 * MODULES.index(m)) }
        split(x, 2)
      when :command
        target = t[:target]
        code, n, fields = COMMANDS.fetch(kind(target)).fetch(t[:format])
        tokens = ->(k) { (t[k] || []).sum { |e| 1 << TOKENS[target].fetch(e) } }
        v = t.except(:type, :target, :format, :produce, :consume)
        missing = fields.keys - v.keys
        raise ArgumentError, "#{target} #{t[:format]}: no #{missing.join(", ")}" unless missing.empty?
        base = v.delete(:mem_baseaddr)
        x = put(fields, v, "#{target} #{t[:format]}") | (base ? address(base, pools) : 0)
        [MODULES.index(target), tokens.(:produce) << 16 | tokens.(:consume) << 32 | code << 48] + split(x, n)
      when :instruction
        target = t[:target]
        bits, formats = INSTRUCTIONS.fetch(kind(target))
        x = 0
        t[:payload].each_with_index do |i, k|
          x |= (i[:raw] || put(formats.fetch(i[:format] || :op), i.except(:format), "#{target} instruction")) << (bits * k)
        end
        [MODULES.index(target) | t[:offset] << 16 | t[:payload].size << 32] + split(x, (bits * t[:payload].size + 63) / 64)
      else raise ArgumentError, "task #{t}"
      end
    [TYPES.index(t[:type]) | (8 * (body.size + 1)) << 16] + body
  end

  # The stream: chunks of whole tasks, each after a header word (its task count and bytes) and padded with zeros to 64 bytes.
  # Returns [words, bytes of each chunk].
  def pack(tasks, pools)
    chunks = []
    tasks.each do |t|
      w = words(t, pools)
      raise ArgumentError, "a task of #{8 * w.size} bytes" if 8 * (w.size + 1) > CHUNK
      chunks << [0, []] if chunks.empty? || 8 * (1 + chunks.last[1].size + w.size) > CHUNK
      chunks.last[0] += 1
      chunks.last[1].concat(w)
    end
    sizes = chunks.map { |_, w| (8 * (w.size + 1) + 63) / 64 * 64 }
    [chunks.zip(sizes).flat_map { |(n, w), size| [n | size << 32] + w + [0] * (size / 8 - 1 - w.size) }, sizes]
  end

  def get(x, fields, signed = [])
    fields.to_h do |k, (at, width)|
      v = x >> at & ((1 << width) - 1)
      v -= 1 << width if signed.include?(k) && v[width - 1] == 1
      [k, v]
    end
  end
  SIGNED = %i[pad_val dim_offset inner_stride outer_stride].freeze

  # words -> tasks, the inverse of pack (an instruction's DPU / IFD format is not in the words: `dpu_format`, and dim or loop
  # definitions stay raw words)
  def unpack(words, pools)
    names = pools.keys
    addr = lambda do |a|
      next [names[a >> 48 & 255], a & 0xff_ffff_ffff] if a[56] == 1
      n, base = pools.select { |_, b| b && a >= b }.max_by { |_, b| b }
      [n, a - base]
    end
    tasks = []
    at = 0
    while at < words.size
      count = words[at] & 0xffff
      stop = at + (words[at] >> 32) / 8
      at += 1
      count.times do
        type = TYPES[words[at] & 255]
        w = words[at + 1...at + (words[at] >> 16 & 0xffff) / 8]
        at += w.size + 1
        tasks << { type: }.merge(
          case type
          when :start_dma then { ch: w[0] & 255, transfers: w[1..].each_slice(3).map { |s, d, n| [addr.(s), addr.(d), n] } }
          when :poll_dma then { ch: w[0] }
          when :token
            x = w[0] | w[1] << 64
            { mode: x[0] == 1 ? :consume : :produce,
              targets: MODULES.each_with_index.flat_map { |m, i| [m] * (x >> (16 + 8 * i) & 255) } }
          when :command
            target = MODULES[w[0]]
            format, (_, _, fields) = COMMANDS[kind(target)].find { |_, (code, _)| code == w[1] >> 48 }
            x = w[2..].each_with_index.sum { |v, i| v << (64 * i) }
            tok = ->(b) { TOKENS[target].select { |_, i| (w[1] >> b)[i] == 1 }.keys }
            v = get(x, fields, SIGNED)
            v[:mem_baseaddr] = addr.(v[:mem_baseaddr]) if v[:mem_baseaddr]
            { target:, format:, produce: tok.(16), consume: tok.(32) }.merge(v)
          when :instruction
            target = MODULES[w[0] & 255]
            bits, formats = INSTRUCTIONS[kind(target)]
            x = w[1..].each_with_index.sum { |v, i| v << (64 * i) }
            { target:, offset: w[0] >> 16 & 0xffff,
              payload: Array.new(w[0] >> 32) do |i|
                v = x >> (bits * i) & ((1 << bits) - 1)
                f = formats.key?(:op) ? :op : kind(target) == :dpu ? dpu_format(v) : :raw
                f == :raw ? { raw: v } : (f == :op ? {} : { format: f }).merge(get(v, formats[f]))
              end }
          end)
      end
      raise "a chunk of other than its size" unless at <= stop && words[at...stop].all?(0)
      at = stop
    end
    tasks
  end

  def dpu_format(v) = v >> 25 != 0 ? :three_input_op : v >> 18 != 0 ? :two_input_op : :one_input_op
end
