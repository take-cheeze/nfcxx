# frozen_string_literal: true
# The Metis generator's second backend: the lowered IR (metis_lower.rb) -> the AI core's task stream, without AxScript and the
# SDK's alto compiler. Only its C compiler (axkernelcc) is still needed.
#
# The batching, the shared buffers of fused residuals and the weight packing are metis_emit.rb's. The rest is ours:
#   - An op is a step: programs for its modules, their commands, and the ODR's token the task handler waits for.
#   - Ops write where the result has to be (a residual's slot, an image's place in a gathered batch): there are no copies.
#   - A step's weights, scales and biases are one blob in the order the core reads them. It is on its way from the card's DDR
#     while the step before computes; so is the next image.
#   - L1 is allocated by the steps a buffer is live in. Where it is too small, blobs lose their head start.
require_relative "metis_dpu"
require_relative "metis_emit"
require_relative "metis_kernel_c"
require_relative "stored_zip"
require_relative "../stream_plan"

module UopGen
  module MetisGen
    class StreamEmitter < Emitter
      Overflow = Class.new(Error) # of L1
      PW = 64 # bytes of a memory word: 64 int8 channels of a pixel
      WORDS = { "int8" => 1, "float16" => 2, "float32" => 4 }.freeze # words of 64 channels
      OUT = { "int8" => [:out_i8, 0], "float16" => [:out_f16, 1], "float32" => [:out_f32, 2] }.freeze
      LAST = DpuAsm::LAST
      L1 = MetisTasks::L1_SIZE - 65_536
      ALL = [[3, 0, 8]].freeze # tiles of a step that may use every set
      SETS = 4 # of the IMC, each 8 input words by 8 output words of 64 x 64 int8
      # Instruction memory we use of each module. The sizes are not documented; alto's largest programs are a little bigger.
      INSTRUCTIONS = { m_ifd_0: 88, m_ifd_1: 8, m_ifd_w: 112, m_odr: 40, d_ifd_0: 88, d_ifd_1: 40, d_odr: 40, m_mvmexe: 48, m_iau: 192,
                       m_dpu: 512, d_iau: 192, d_dpu: 512 }.freeze

      # Cycles, roughly: a step's own, and a 64 x 64 tile of weights from DDR.
      STEP = 1500
      TILE = 160
      FILL = 45 # the same tile from L1 into the IMC
      RATE = 12 # bytes a queue brings, with four cores at it

      STRAIGHT = 64 # words the IAU reduces without a loop

      # An L1 buffer, live from step `first` to `last`.
      Buf = Struct.new(:name, :bytes, :first, :last, :at)
      # A tensor in a buffer: images n0 .. n0 + n, h x w pixels of `total` channel blocks, its own at off .. off + c.
      View = Struct.new(:buf, :n0, :n, :h, :w, :off, :c, :total, :dtype) do
        def words = WORDS.fetch(dtype)
        def pixel = total * words * PW
      end
      # StreamPlan's step: loads from DDR or L2 addresses; emit: -> (core, bank) { its commands }; program: the same for its banks, the IMC's
      # sets, where that is apart.
      Step = Struct.new(:name, :loads, :bufs, :takes, :cycles, :banks, :fill, :program, :chain, :emit, :bank)
      QUEUES = { weights: [2, 3], input: [0, 1] }.freeze # DMA channels
      MACHINE = Machine.new(memory: L1, queues: QUEUES.keys, align: PW, rate: RATE, banks: SETS).freeze

      # ---- the core's side: tasks, and programs that stay in the modules' instruction memories

      class Core
        Full = Class.new(StandardError)
        READERS = %i[m_ifd_0 d_ifd_0 d_ifd_1].freeze # of what a step before wrote (m_ifd_1 reads constants)
        attr_reader :tasks

        def initialize
          @tasks = []
          @mem = Hash.new { |h, k| h[k] = [] }
          @running = [] # the waits for the steps' last commands
        end

        # A step's commands, to wait for with #finish. chain: queued behind the step before, which may still run: the hardware starts what
        # reads L1 when the last write there is done. When a module's memory is full, every one is taken as empty and the step starts over,
        # with nothing running.
        def step(chain, &)
          at = @tasks.size
          yield
          link(at) if chain && @running[-1]
        rescue Full
          raise Error, "a step's programs do not fit the instruction memory" if @mem.empty?
          @tasks.slice!(at..)
          if chain # its #finish comes now, and does nothing when it is due
            finish
            @running << nil
          end
          @mem.clear
          yield
        ensure
          @running << (@tasks[-1][:type] == :token ? @tasks.pop : nil)
        end

        def finish
          @running.shift&.then { |t| @tasks << t }
        end

        def link(at)
          last = @tasks[...at].rindex { |t| t[:type] == :command && %i[m_odr d_odr].include?(t[:target]) }
          odr = @tasks[last]
          readers = @tasks[at..].select { |t| t[:type] == :command && READERS.include?(t[:target]) }.uniq { |t| t[:target] }
          readers.each { |t| t[:consume] += [odr[:target]] }
          odr[:produce] += readers.map { |t| t[:target] }
        end

        def dma(ch, transfers) = @tasks << { type: :start_dma, ch:, transfers: }

        def poll(ch) = @tasks << { type: :poll_dma, ch: }

        def cmd(target, format, produce: [], consume: [], **f) = @tasks << { type: :command, target:, format:, produce:, consume:, **f }

        def done(target) = @tasks << { type: :token, mode: :consume, targets: [target] }

        # Where a program is in the module's memory, loading it if it is not there.
        def program(target, code)
          mem = @mem[target]
          at = (0..mem.size - code.size).find { |i| mem[i, code.size] == code }
          return at if at
          raise Full if mem.size + code.size > INSTRUCTIONS.fetch(target)
          @tasks << { type: :instruction, target:, offset: mem.size, payload: code }
          mem.concat(code)
          mem.size - code.size
        end

        # Words from (or to) buf: dims [first, end, bytes apart], loops [[inner count, step], [outer count, step]] a dim. The outer loops
        # are outside the inner ones, the first dim's outermost. A read outside a dim's range is `pad`, but for the last dim's, which is not
        # checked.
        def scan(target, buf, dims, loops, pad: 0, transpose: 0, **tokens)
          d = program(target, dims.map { |from, to, by| { format: :dim_def, dim_offset: from, dim_width: to, mem_stride: by } })
          l = program(target, loops.map do |(ni, si), (no, so)|
            { format: :loop_def, inner_length: ni, inner_stride: si, outer_length: no, outer_stride: so }
          end)
          cmd(target, :def_based, mem_baseaddr: [:l1, buf.at], pad_val: pad, mask_start: 0, mask_end: 64, mem_offset: 0, ring_buf_size: 0,
                                  dim_def_ptr: d, loop_def_ptr: l, num_dim: dims.size, vect_dim: dims.size - 1, vtrsp_mode: transpose, pad_mode: 0,
                                  mem_bsize: buf.bytes, **tokens)
        end

        def linear(target, buf, off, bytes, **tokens)
          cmd(target, :linear, mem_baseaddr: [:l1, buf.at + off], compression: 0, length: bytes / PW, **tokens)
        end
      end

      # ---- the program

      attr_reader :consts, :l2, :kernel

      # l2: bytes of constants to keep in L2 instead of DDR.
      def build(bb, half, l2: 0)
        @segs = segments(bb, half)
        ok = (bb % @segs[-1][1]).zero? && @segs.each_cons(2).all? { |a, b| (b[1] % a[1]).zero? }
        raise Error, "segment batches #{@segs.map { |s| s[1] }}" unless ok
        a = @ir.ops[0].a
        tx = @ir.t[@ir.ops[0].name]
        @xs = a["layout"] == "stem" ? [a["rows"], a["cols"] / 16, 1] : [tx.h, tx.w, tx.c / 64]
        @bb = bb
        @steps = []
        @blobs = {} # name -> [offset, bytes]
        @consts = String.new(encoding: Encoding::BINARY)
        @out_at = {}
        at = 0
        @ir.outputs.each do |o|
          t = @ir.t[o]
          @out_at[o] = [at, t.h * t.w * t.c / 64 * WORDS.fetch(t.dtype) * PW]
          at += @out_at[o][1] * bb
        end
        (0...bb).step(@segs[-1][1]) { |base| segment(@segs.size - 1, base, nil) }
        @l2 = to_l2(l2)
        plan = StreamPlan.new(MACHINE, @steps)
        sizes = { ddr_input: bb * @xs.reduce(:*) * PW, ddr_output: at, ddr_constant: @consts.bytesize }
        sizes[KernelC::L2] = @l2.bytesize unless @l2.empty?
        @kernel = MetisTasks::Kernel.new(tasks(plan), plan.bytes, sizes)
      rescue StreamPlan::Overflow => e
        raise Overflow, "L1: #{e.message}"
      end

      # Moves the blobs that are loaded most often to a pool in L2, as many as fit; returns that pool.
      def to_l2(room)
        loads = @steps.filter_map { |s| s.loads[:weights] }.group_by { |(_, at), *| at }
        hot = String.new(encoding: Encoding::BINARY)
        cold = String.new(encoding: Encoding::BINARY)
        loads.sort_by { |at, l| [-l.size, at] }.each do |at, l|
          bytes = l[0][2]
          pool, name = hot.bytesize + bytes <= room ? [hot, KernelC::L2] : [cold, :ddr_constant]
          l.each { |x| x[0] = [name, pool.bytesize] }
          pool << @consts.byteslice(at, bytes)
        end
        @consts = cold.empty? ? "\0".b * PW : cold # the runtime refuses an empty pool
        hot
      end

      # What the runtime needs: model.json of a "default"-type .axm.
      def model(kernel)
        pool = ->(name, kind, **o) { { name:, size: kernel.sizes[name.to_sym], alignment: 64, memory: "ddr", depth: 1, buffer_types: [kind] }.merge(o) }
        l2 = kernel.sizes.key?(KernelC::L2) ? [pool.("l2_constant", "constant", memory: "l2", blob_file: "l2_constant.bin")] : []
        { name: "ai_core_kernel_0", type: "default", version: "5.0", generation: "omega",
          memory_pools: [pool.("ddr_input", "input"), pool.("ddr_output", "output"), pool.("ddr_constant", "constant", blob_file: "ddr_constant.bin"), *l2],
          inputs: [{ name: "x_0", memory_pool: "ddr_input", offset: 0, size: kernel.sizes[:ddr_input], shape: [@bb, *@xs, 64], dtype: "int8" }],
          outputs: @ir.outputs.each_with_index.map do |o, i|
            t = @ir.t[o]
            { name: "out#{i}_1", memory_pool: "ddr_output", offset: @out_at[o][0], size: @out_at[o][1] * @bb,
              shape: [@bb, t.h, t.w, t.c / 64, 64], dtype: t.dtype }
          end,
          kernels: [{ name: "ai_core_kernel_0", arguments: KernelC.args(kernel).map(&:to_s), pipeline_stage: 0, source_file: "ai_core_kernel_0.c",
                      functions: {} }] }
      end

      # The container the SDK's runtime loads.
      def write(path, axkernelcc, bb, half, l2: 0)
        kernel = build(bb, half, l2:)
        c = KernelC.program({ ai_core_kernel_0: kernel })
        zip = StoredZip.new
        { "ai_core_kernel_0.c" => c, "ai_core_kernel_0.elf" => KernelC.compile(c, axkernelcc), "ddr_constant.bin" => @consts,
          "model.json" => JSON.pretty_generate(model(kernel)), **(@l2.empty? ? {} : { "l2_constant.bin" => @l2 }) }.each { |n, d| zip.add(n, d.bytesize, "all") { d } }
        zip.write("#{path}.tmp", 1)
        File.rename("#{path}.tmp", path)
        kernel
      end

      private

      # ---- steps

      def buffer(name, bytes) = Buf.new(name, bytes)

      def view(name, t, n, total: t.c / 64, off: 0, dtype: t.dtype)
        View.new(buffer(name, n * t.h * t.w * total * WORDS.fetch(dtype) * PW), 0, n, t.h, t.w, off, t.c / 64, total, dtype)
      end

      def image(v, i) = v.dup.tap { |o| o.n0, o.n = v.n0 + i, 1 }

      # words: what the busiest module handles. tiles: what `program` puts into the IMC; without that, the step programs it itself.
      def step(name, bufs, loads = {}, takes = [], words: bufs.map(&:bytes).max / PW, tiles: nil, program: nil, chain: !program.nil?, &emit)
        if @image && bufs.include?(@image[1]) # the first use of an image brings it
          loads = loads.merge(input: @image)
          @image = nil
        end
        banks = tiles ? tiles[-1][0] + 1 : 0
        fill = program && tiles.sum { |_, _, rows| rows } * program[0] * FILL
        @steps << Step.new(name, loads, bufs, takes, STEP + words, banks, fill, program&.last, chain, emit)
      end

      def blob(name)
        @blobs[name] ||= begin
          data = yield
          at = @consts.bytesize
          @consts << data
          [at, data.bytesize]
        end
        at, bytes = @blobs[name]
        [[:ddr_constant, at], buffer("#{name}'s weights", bytes), bytes]
      end

      # Segment i on the images from `base`; dest: where its last tensor goes (a view of the gathered batch).
      def segment(i, base, dest)
        ops, batch = @segs[i]
        var, home = {}, {}
        if i.zero?
          h, w, c = @xs
          bytes = h * w * c * PW
          raise Error, "a batch of #{batch} in the first segment" unless batch == 1 || base % batch == 0
          x = View.new(buffer("image #{base}", batch * bytes), 0, batch, h, w, 0, c, c, "int8")
          @image = [[:ddr_input, base * bytes], x.buf, batch * bytes]
          var[@ir.ops[0].name] = x
        else
          pb = @segs[i - 1][1]
          t = @segs[i - 1][0][-1].name
          key, off, total = @homes.fetch(t, [nil, 0, @ir.t[t].c / 64])
          all = view("#{t} gathered", @ir.t[t], batch, total:, off:)
          home[key] = all.buf if key
          (batch / pb).times do |g|
            part = all.dup
            part.n0, part.n = g * pb, pb
            segment(i - 1, base + g * pb, part)
          end
          var[t] = all
        end
        ops.each do |op|
          op_step(op, batch, var, home, op.equal?(ops[-1]) ? dest : nil)
          store(op.name, var[op.name], base) if @ir.outputs.include?(op.name)
        end
      end

      # Where op's result goes: `dest`, its slot, or a buffer of its own.
      def place_for(name, batch, home, dest)
        return dest if dest
        t = @ir.t[name]
        return view(name, t, batch) unless @homes.key?(name)
        key, off, total = @homes[name]
        v = view(key, t, batch, total:, off:)
        v.buf = (home[key] ||= v.buf)
        v
      end

      def store(name, v, base)
        raise Error, "output #{name} in a slot" unless v.off.zero? && v.c == v.total
        at, bytes = @out_at[name]
        step("store #{name}", [v.buf], {}, [:input]) do |core|
          transfer(core, :input, [:l1, v.buf.at + v.n0 * v.h * v.w * v.pixel], [:ddr_output, at + base * bytes], v.n * bytes)
            .each { |ch| core.poll(ch) }
        end
      end

      def op_step(op, batch, var, home, dest)
        a = op.a
        n = op.name
        src = var[op.srcs[0]]
        return var[n] = src if op.kind == "slice"
        if op.kind == "add"
          return var[n] = add(op, var, batch, home, dest)
        end
        d = var[n] = place_for(n, batch, home, dest)
        case op.kind
        when "conv" then conv(op, src, d)
        when "convres" then convres(op, src, var[op.srcs[1]], d)
        when "convT" then conv_transpose(op, src, d)
        when "maxpool" then maxpool(n, src, d, a["k"], a["s"], a["p"])
        when "gap" then gap(op, src, d)
        when "concat"
          op.srcs.zip(a["offs"]).each do |s, off|
            next if var[s].buf.equal?(d.buf)
            part = d.dup
            part.off, part.c = d.off + off, var[s].c
            copy("#{n} of #{s}", var[s], part)
          end
        when "mul" then mul(op, src, var[op.srcs[1]], d)
        when "qadd" then scaled_add(op, var, d)
        when "qmul" then mul_around(op, src, var[op.srcs[1]], d)
        when "upsample" then upsample(n, src, d, a["scale"])
        when "dilate" then dilate(n, src, d, a["s"], a["lo"], a["fill"])
        when "edgepad" then edgepad(n, src, d)
        when "rsup" then resize_up(op, src, d)
        when "resize" then resize(op, src, d)
        when "attn" then attention(op, *op.srcs.map { |s| var[s] }, d)
        else raise Error, "#{n}: no task stream for a #{op.kind} (metis_gen.rb writes the AxScript program)"
        end
      end

      # Every word of a view in order: [dims, loops].
      def words(v)
        [[[v.n0 * v.h * v.w, (v.n0 + v.n) * v.h * v.w, v.pixel], [v.off * v.words, (v.off + v.c) * v.words, PW]],
         [[[1, 0], [v.n * v.h * v.w, 1]], [[v.c * v.words, 1], [1, 0]]]]
      end

      # The elementwise path: a (int8, IFD 0) and maybe b (float, IFD 1) -> out, `program` a word of 64 channels.
      def elementwise(name, a, b, out, program, bcast: false, scale: nil, constants: 1)
        step(name, [a.buf, b&.buf, out.buf, scale&.at(1)].compact, scale ? { weights: scale } : {}, chain: true) do |core|
          core.scan(:d_ifd_0, a.buf, *words(a))
          core.cmd(:d_dwpu, :bypass)
          core.cmd(:d_iau, :bypass)
          core.linear(:d_ifd_1, scale[1], 0, scale[2]) if scale
          if b
            dims, loops = words(b)
            if bcast # b is one pixel an image
              dims = [[b.n0, b.n0 + b.n, b.pixel], [0, 1, 0], dims[1]]
              loops = [[[1, 0], [b.n, 1]], [[1, 0], [a.h * a.w, 0]], loops[1]]
            end
            core.scan(:d_ifd_1, b.buf, dims, loops)
          end
          iter = a.n * a.h * a.w * a.c
          if scale then run_dpu(core, :d_dpu, Array.new(constants) { |i| load_reg(32 + i) } + program, constants, iter)
          else core.cmd(:d_dpu, :loop_only, loop_start: core.program(:d_dpu, program), loop_len: program.size, loop_iter: iter)
          end
          core.scan(:d_odr, out.buf, *words(out), produce: [:sw])
          core.done(:d_odr)
        end
      end

      def in1(v) = { "float16" => 17, "float32" => 18 }.fetch(v.dtype)

      def copy(name, a, out)
        raise Error, "#{name}: a copy of #{a.dtype}" unless a.dtype == "int8"
        elementwise(name, a, nil, out, [{ format: :one_input_op, opcode: DpuAsm::OPS[:mov][0], dst: LAST + OUT.fetch(out.dtype)[1], src0: 0 }])
      end

      # int8 words the elementwise path only moves: `reads` and `writes` are [dims, loops] (Core#scan) of as many words.
      def move(core, a, reads, out, writes, count, pad: 0, transpose: 0)
        core.scan(:d_ifd_0, a.buf, *reads, pad:)
        core.cmd(:d_dwpu, :bypass)
        core.cmd(:d_iau, :bypass)
        at = core.program(:d_dpu, [{ format: :one_input_op, opcode: DpuAsm::OPS[:mov][0], dst: LAST, src0: 0 }])
        core.cmd(:d_dpu, :loop_only, loop_start: at, loop_len: 1, loop_iter: count)
        core.scan(:d_odr, out.is_a?(Buf) ? out : out.buf, *writes, transpose:, produce: [:sw])
        core.done(:d_odr)
      end

      def rows(v) = [v.n0 * v.h, (v.n0 + v.n) * v.h, v.w * v.pixel]

      # Every pixel f times across, every row f times down.
      def upsample(name, x, out, f)
        step(name, [x.buf, out.buf]) do |core|
          reads = [[rows(x), [0, 1, 0], [0, x.w, x.pixel], [x.off, x.off + x.c, PW]],
                   [[[1, 0], [x.n * x.h, 1]], [[1, 0], [f, 0]], [[f, 0], [x.w, 1]], [[x.c, 1], [1, 0]]]]
          move(core, x, reads, out, words(out), out.n * out.h * out.w * out.c)
        end
      end

      # Pixel (i, j) to (lo + s i, lo + s j), `fill` elsewhere: what a read outside the input gives.
      def dilate(name, x, out, s, lo, fill)
        step(name, [x.buf, out.buf]) do |core|
          count = out.n * out.h * out.w * out.c
          move(core, x, [[[1, 0, PW], [0, 1, PW]], [[[1, 0], [count, 0]], [[1, 0], [1, 0]]]], out, words(out), count, pad: fill)
          to = [[[out.n0, out.n0 + out.n, out.h * out.w * out.pixel], [lo, out.h, out.w * out.pixel], [lo, out.w, out.pixel],
                 [out.off, out.off + out.c, PW]],
                [[[1, 0], [out.n, 1]], [[1, 0], [x.h, s]], [[1, 0], [x.w, s]], [[out.c, 1], [1, 0]]]]
          move(core, x, words(x), out, to, x.n * x.h * x.w * x.c)
        end
      end

      # The border pixels once more around the image: the image, its first and last column, then the first and last row of that.
      def edgepad(name, x, out)
        step(name, [x.buf, out.buf]) do |core|
          part = lambda do |v, y, h, x0, w|
            [[[v.n0, v.n0 + v.n, v.h * v.w * v.pixel], [y, y + h, v.w * v.pixel], [x0, x0 + w, v.pixel], [v.off, v.off + v.c, PW]],
             [[[1, 0], [v.n, 1]], [[1, 0], [h, 1]], [[1, 0], [w, 1]], [[v.c, 1], [1, 0]]]]
          end
          copy = ->(from, y, x0, y1, x1, h, w) { move(core, from, part.(from, y, h, x0, w), out, part.(out, y1, h, x1, w), x.n * h * w * x.c) }
          copy.(x, 0, 0, 1, 1, x.h, x.w)
          copy.(x, 0, 0, 1, 0, x.h, 1)
          copy.(x, 0, x.w - 1, 1, x.w + 1, x.h, 1)
          copy.(out, 1, 0, 0, 0, 1, out.w)
          copy.(out, x.h, 0, x.h + 1, 0, 1, out.w)
        end
      end

      def add(op, var, batch, home, dest)
        raise Error, "#{op.name}: an add with relu" if Lower.truthy(op.a["relu"])
        x, y = op.srcs.sort_by.with_index { |s, i| [var[s].dtype == "int8" ? 0 : 1, i] }
        raise Error, "#{op.name}: no int8 operand" unless var[x].dtype == "int8"
        b = as_float(y, var[y], batch)
        # in place of the identity where nobody else wants that
        mine = @last_use[root(x)] == @order[op.name] && !@ir.outputs.include?(x) && root(x) == x && !@homes.key?(x) && !@homes.key?(op.name)
        d = dest || (mine ? var[x] : place_for(op.name, batch, home, nil))
        elementwise(op.name, var[x], b, d, [two(:add, LAST, 0, in1(b))])
        d
      end

      # x y scale: the scale is a constant ahead of y in IFD 1's stream.
      def mul(op, x, y, d)
        b = as_float(op.srcs[1], y, x.n)
        w = blob("#{op.name}.scale") { [op.a["scale"]].pack("e") * 64 }
        dpu = DpuAsm.new({ scale: 32 })
        dpu.push_op(:mul, OUT.fetch(d.dtype)[0], dpu.mul(:mvm, b.dtype == "float16" ? :in1_f16 : :in1_f32), :scale, last: true)
        elementwise(op.name, x, b, d, dpu.finish, bcast: b.h * b.w == 1 && x.h * x.w > 1, scale: w)
      end

      # (x - za) g + zo = x g + (zo - za g), g = (y - zb) scale
      def mul_around(op, x, y, d)
        a = op.a
        raise Error, "#{op.name}: #{op.srcs[0]} is not int8" unless x.dtype == "int8"
        b = as_float(op.srcs[1], y, x.n)
        w = blob("#{op.name}.scales") { [a["scale"], -a["zb"] * a["scale"], -a["za"], a["zo"]].map { |v| [v].pack("e") * 64 }.join }
        dpu = DpuAsm.new({ k: 32, kz: 33, za: 34, zo: 35 })
        g = dpu.fma(b.dtype == "float16" ? :in1_f16 : :in1_f32, :k, :kz)
        dpu.push_op(:fma, OUT.fetch(d.dtype)[0], :mvm, g, dpu.fma(g, :za, :zo), last: true)
        elementwise(op.name, x, b, d, dpu.finish, bcast: b.h * b.w == 1 && x.h * x.w > 1, scale: w, constants: 4)
      end

      # x kx + (y ky + c), the constants ahead of y in IFD 1's stream
      def scaled_add(op, var, d)
        a = op.a
        (x, kx), (y, ky) = op.srcs.zip(a.values_at("ka", "kb")).sort_by.with_index { |(s, _), i| [var[s].dtype == "int8" ? 0 : 1, i] }
        raise Error, "#{op.name}: no int8 operand" unless var[x].dtype == "int8"
        b = as_float(y, var[y], var[x].n)
        w = blob("#{op.name}.scales") { [kx, ky, a["c"]].map { |v| [v].pack("e") * 64 }.join }
        dpu = DpuAsm.new({ kx: 32, ky: 33, c: 34 })
        dpu.push_op(:fma, OUT.fetch("int8")[0], :mvm, :kx, dpu.fma(b.dtype == "float16" ? :in1_f16 : :in1_f32, :ky, :c), last: true)
        elementwise(op.name, var[x], b, d, dpu.finish, scale: w, constants: 3)
      end

      def two(name, dst, s0, s1) = { format: :two_input_op, opcode: DpuAsm::OPS[name][0], dst:, src0: s0, src1: s1 }

      # An IFD 1 operand is float.
      def as_float(name, v, batch)
        return v unless v.dtype == "int8"
        f = view("#{name} as float", @ir.t[name], batch, dtype: "float16")
        copy("#{name} as float", v, f)
        f
      end

      def maxpool(name, x, out, k, s, p)
        step(name, [x.buf, out.buf], words: k * k * out.n * out.h * out.w * out.c, chain: true) do |core|
          core.scan(:d_ifd_0, x.buf,
                    [[x.n0, x.n0 + x.n, x.h * x.w * x.pixel], [-p, x.h, x.w * x.pixel], [-p, x.w, x.pixel], [x.off, x.off + x.c, PW]],
                    [[[1, 0], [x.n, 1]], [[k, 1], [out.h, s]], [[k, 1], [out.w, s]], [[1, 0], [x.c, 1]]], pad: -128)
          core.cmd(:d_dwpu, :bypass)
          at = core.program(:d_dpu, [{ format: :one_input_op, opcode: DpuAsm::OPS[:mov][0], dst: LAST, src0: 0 }])
          core.cmd(:d_dpu, :loop_only, loop_start: at, loop_len: 1, loop_iter: out.n * out.h * out.w * out.c)
          core.scan(:d_odr, out.buf, *words(out), produce: [:sw])
          reduce(core, 2, k * k, out.n * out.h * out.w * out.c)
          core.done(:d_odr)
        end
      end

      # d_iau: count words -> one, `iter` times (opcode 2: maximum, 4: sum). What does not fit as one straight program is a loop between
      # a first and a last part, the running value in the registers from one command to the next: for each result three commands,
      # so everything after the IAU has to have its command already.
      def reduce(core, opcode, count, iter)
        op = ->(o, dst, a, b) { { opcode: o, rfs: 0, dst:, src0: a, src1: b } }
        first = op.(1, 0, 10, 0)
        more = ->(i) { op.(opcode, i % 8, (i - 1) % 8, 10) }
        last = op.(1, 9, (count - 1) % 8, 9)
        run = lambda do |code, n|
          core.cmd(:d_iau, :standard, loop_start: core.program(:d_iau, code), loop_len: code.size, loop_iter: n)
        end
        return run.([first, *(1...count).map(&more), last], iter) if count <= STRAIGHT
        loops, rest = (count - 1).divmod(8)
        iter.times do
          run.([first], 1)
          run.((1..8).map(&more), loops)
          run.([*(1..rest).map(&more), last], 1)
        end
      end

      # The average over an image: a float, or for an int8 result ([+ 128] scale).
      def gap(op, x, out)
        a = op.a
        int8 = out.dtype == "int8"
        consts = [1.0 / a["area"]] + (int8 ? [128.0, a["scale"]] : [])
        w = blob("#{op.name}.scale") { consts.map { |c| [c].pack("e") * 64 }.join }
        dpu = DpuAsm.new({ area: 32, off: 33, scale: 34 })
        if int8
          v = dpu.mul(:mvm, :area)
          v = dpu.add(v, :off) if a["in_off"]
          dpu.push_op(:mul, :out_i8, v, :scale, last: true)
        else dpu.push_op(:mul, :out_f32, :mvm, :area, last: true)
        end
        init = consts.each_index.map { |i| load_reg(32 + i) }
        code = init + dpu.finish
        step(op.name, [x.buf, out.buf, w[1]], { weights: w }, chain: true) do |core|
          core.scan(:d_ifd_0, x.buf,
                    [[x.n0, x.n0 + x.n, x.h * x.w * x.pixel], [0, x.h * x.w, x.pixel], [x.off, x.off + x.c, PW]],
                    [[[1, 0], [x.n, 1]], [[x.h * x.w, 1], [1, 0]], [[1, 0], [x.c, 1]]])
          core.cmd(:d_dwpu, :bypass)
          core.linear(:d_ifd_1, w[1], 0, w[2])
          run_dpu(core, :d_dpu, code, init.size, x.n * x.c)
          core.scan(:d_odr, out.buf, *words(out), produce: [:sw])
          reduce(core, 4, x.h * x.w, x.n * x.c)
          core.done(:d_odr)
        end
      end

      def load_reg(reg) = { format: :one_input_op, opcode: DpuAsm::OPS[:mov][0], dst: reg, src0: DpuAsm::IN[:in1_f32] }

      def run_dpu(core, target, code, init, iter)
        at = core.program(target, code)
        core.cmd(target, :standard, init_start: at, init_len: init, loop_start: at + init, loop_len: code.size - init, loop_iter: iter)
      end

      # ---- convolutions

      # What the IFD reads for an output pixel, [kh, kw, ci] words: `from` the first channel block, `copies` of them all; `bias`: a word
      # more of -128. sh, sw: input pixels from one step to the next, a step computing `icr` output pixels of a row.
      Window = Struct.new(:kh, :kw, :from, :ci, :sh, :sw, :pad, :pad_val, :icr, :bias, :copies) do
        def words = kh * kw * (ci + bias) * copies
      end

      def conv(op, x, d)
        a = op.a
        n = op.name
        w = a["w"]
        bias = a["rows"] ? 1 : 0
        if a["stem"]
          k = Window.new(w.shape[2], 2, 0, 1, 2, 1, 0, 0, 8, 0, 1)
          return imc(op, n, x, d, k, 1, 0) { Pack.stem_sw(w) }
        end
        kh, kw = w.shape[2, 2]
        s, p = a["stride"], a["pad"]
        if Lower.dw?(op)
          icr = @ir.t[n].w > 1 && s <= 2 ? @dw_icr : 1
          gops = cached("_gops_#{n}") { a.fetch("blockdiag", false) ? Pack.sparse_ops(w) : Pack.group_ops(w, a["groups"]) }
          gops.each do |o0, part, i0, nib|
            k = Window.new(kh, kw + (icr - 1) * s, i0, nib, s, s * icr, p, a["pad_val"], icr, 0, 1)
            imc(op, "#{n}.#{o0}", x, d, k, part.shape[0] / 64, o0) { Pack.weight(part, icr, s) }
          end
          return
        end
        raise Error, "#{n}: a bias row and a #{kh}x#{kw} kernel" if bias == 1 && [kh, kw, p] != [1, 1, 0]
        icr = kh == 3 && s == 1 && @ir.t[n].h >= 56 ? 2 : 1
        k = Window.new(kh, kw + (icr - 1) * s, 0, w.shape[1] / 64, s, s * icr, p, a["pad_val"] || 0, icr, bias, 1)
        imc(op, n, x, d, k, w.shape[0] / 64, 0) do
          pk = Pack.weight(w, icr, s)
          bias == 1 ? Pack.append_bias(pk, a["rows"]) : pk
        end
      end

      # The 1x1 convolution with the residual added in the accumulator: identity tiles over the slot beside its input.
      def convres(op, x, idn, d)
        a = op.a
        raise Error, "#{op.name}: input and identity in two buffers" unless x.off.zero? && idn.buf.equal?(x.buf)
        z = x.dup
        z.c = z.total
        k = Window.new(1, 1, 0, z.total, 1, 1, 0, 0, 1, a["rows"] ? 1 : 0, a["kparts"].shape[0])
        imc(op, op.name, z, d, k, d.c, 0) { Pack.res_weight(a["w"], a["kparts"], x.c, a["rows"]) }
      end

      # One 1x1 convolution for each output phase.
      def conv_transpose(op, x, d)
        a = op.a
        s = a["stride"]
        co, ci, kk, = a["w"].shape
        s.times do |dy|
          s.times do |dx|
            w = ND.new("int8", [co, ci, 1, 1], (0...(co * ci)).map { |j| a["w"].data[j * kk * kk + dy * kk + dx] })
            b = f32s((0...co).map { |o| a["b"].data[(o * kk + dy) * kk + dx] })
            k = Window.new(1, 1, 0, ci / 64, 1, 1, 0, 0, 1, 0, 1)
            imc(op, "#{op.name}.#{dy}#{dx}", x, d, k, co / 64, 0, phase: [s, dy, dx], b:) { Pack.weight(w) }
          end
        end
      end

      # A bilinear upscale of an edge-padded input: a depthwise 3x3 convolution for each output phase.
      def resize_up(op, x, d)
        a = op.a
        s = a["s"]
        phase = op.dup
        phase.a = { "m" => ND.full("float32", [d.c * 64], a["m"]) }
        icr = x.w > 3 ? @dw_icr : 1
        s.times do |ry|
          s.times do |rx|
            kernel = a["w"].data[(ry * s + rx) * 9, 9]
            block = cached("_rsup_#{kernel}") { Pack.group_ops(ND.new("int8", [64, 1, 3, 3], kernel * 64), 64)[0][1] }
            d.c.times do |c|
              k = Window.new(3, 3 + icr - 1, c, 1, 1, icr, 0, 0, icr, 0, 1)
              imc(phase, "#{op.name}.#{ry}#{rx}.#{c}", x, d, k, 1, c, phase: [s, ry, rx]) { Pack.weight(block, icr, 1) }
            end
          end
        end
      end

      # Any other bilinear resize: the columns, then the rows, each a blend of two neighbours to int8.
      def resize(op, x, d)
        t = @ir.t[op.name]
        wide = View.new(buffer("#{op.name}'s columns", x.n * x.h * d.w * d.c * PW), 0, x.n, x.h, d.w, 0, d.c, d.c, "int8")
        blend("#{op.name} across", x, wide, 2, Lower.resize_matrix(x.w, t.w, op.a["align"]))
        blend("#{op.name} down", wide, d, 1, Lower.resize_matrix(x.h, t.h, op.a["align"]))
      end

      # d's index o along `axis` (1: rows, 2: columns) = the sum of weight x[i] over taps[o] = { i => weight }, / 127. A step computes up to
      # 8 neighbouring outputs from the up to 8 inputs they need, one input word a tile's row, and does so wherever the same weights
      # come again at a constant distance.
      def blend(name, x, d, axis, taps)
        chunks(taps, x.n * [x.h, x.w][2 - axis] * x.c).each_with_index do |(first, outs, from, words, count, by_out, by_in), part|
          w = blob("#{name}.#{part}") do
            data = Array.new(words * 64 * outs * 64, 0)
            words.times do |i|
              outs.times do |o|
                v = taps[first + o].fetch(from + i, 0)
                64.times { |lane| data[((i * 64 + lane) * outs + o) * 64 + lane] = v }
              end
            end
            data.pack("c*") + f32_word([MetisGen.f32(1 / 127.0)] * 64)
          end
          code = [load_reg(64)] + Array.new(outs) { |o| two(:mul, OUT.fetch("int8")[1] + (o == outs - 1 ? LAST : 0), 0, 64) }
          size = [x.h, x.w]
          size[axis - 1] = count
          reads, writes = [[x, from, words, by_in], [d, first, outs, by_out]].map do |v, at, inner, by|
            dims = [[v.n0, v.n0 + v.n, v.h * v.w * v.pixel], [0, v.h, v.w * v.pixel], [0, v.w, v.pixel], [v.off, v.off + v.c, PW]]
            loops = [[[1, 0], [v.n, 1]], [[1, 0], [size[0], 1]], [[1, 0], [size[1], 1]], [[1, 0], [v.c, 1]]]
            dims[axis][0] = at
            loops[axis] = [[inner, 1], [count, by]]
            [dims, loops]
          end
          tiles = [[0, 0, words]]
          pixels = x.n * size[0] * size[1] * x.c
          step("#{name} from #{first}", [x.buf, d.buf, w[1]], { weights: w }, words: pixels * [words, outs].max, tiles:,
                                                                              program: weights(w[1], tiles, outs)) do |core, bank|
            multiply(core, x.buf, reads, d.buf, writes, in_bank(tiles, bank), outs, pixels, code, 1) { core.linear(:m_ifd_1, w[1], w[2] - 4 * PW, 4 * PW) }
          end
        end
      end

      # The outputs of a blend in steps: [first output, outputs, first input, inputs, how often, outputs and inputs from one time to the
      # next]. The weights come again after some period: of all periods, the one that takes the fewest cycles for `lines` such lines.
      def chunks(taps, lines)
        (1..[taps.size, 127].min).filter_map do |period|
          at = 0
          list = []
          while at < period
            n = [8, period - at].min.downto(1).find { |k| window(taps, at, k)[1] <= 8 }
            list.concat(repeats(taps, at, n, period))
            at += n
          end
          list if list.all? { |c| c[3] <= 8 }
        end.min_by { |list| list.sum { |_, n, _, words, count| STEP + TILE * words * n + lines * [words, n].max * count } }
      end

      # What outputs at, at + 1, ... at + n - 1 read: [first input, inputs, weights by output and input from there].
      def window(taps, at, n)
        list = taps[at, n]
        from = list.map { |t| t.keys.min }.min
        [from, list.map { |t| t.keys.max }.max - from + 1, list.map { |t| t.transform_keys { |i| i - from } }]
      end

      # The n outputs from `at` on and the same ones of every later period, those with equal weights at equal distances together.
      def repeats(taps, at, n, period)
        runs = []
        at.step(taps.size - 1, period) do |i|
          m = [n, taps.size - i].min
          from, words, w = window(taps, i, m)
          run, same = runs[-1]
          if run && same == [m, w]
            by = from - run[2] - run[6] * (run[4] - 1)
            if by < 128 && (run[4] == 1 || by == run[6])
              run[4] += 1
              run[6] = by
              next
            end
          end
          runs << [[i, m, from, words, 1, period, 0], [m, w]]
        end
        runs.map(&:first)
      end

      # softmax(scale q k') v over the pixels, a head and an image at a time, in float18 as the SDK's kernel rounds it: the scores to fp16
      # with k in the IMC; the softmax's int8 numerators, and each row's 1 / sum behind them; their product with v in the IMC.
      def attention(op, q, k, v, d)
        a = op.a
        n = op.name
        heads = a["heads"]
        qb, vb = q.c / heads, v.c / heads
        rows, keys = q.h * q.w, k.h * k.w
        words = -(-keys / 64)
        # the scores have to be exact in fp16, as they are in float18
        raise Error, "#{n}: scale #{a["scale"]}" unless a["scale"].between?(2.0**-14, 65_504 / (qb * 64 * 128.0 * 128))
        all = ->(x) { f32_word([MetisGen.f32(x)] * 64) }
        scale = a["out_scale"].is_a?(ND) ? a["out_scale"].data : [a["out_scale"].to_f] * (vb * 64)
        table = ->(l) { l.table.data.pack("e*") }
        parts = { scale: all.(a["scale"]), mask: f32_word(Array.new(64) { |i| (words - 1) * 64 + i < keys ? 0.0 : -127.0 }),
                  exp0: table.(a["exp_l"][0]), exp1: table.(a["exp_l"][1]), inv0: table.(a["_inv_l"][0]), inv1: table.(a["_inv_l"][1]),
                  one: all.(127.0), two: all.(2.0), back: all.(1 / 127.0) }
        vb.times { |c| parts[:"out#{c}"] = f32_word(scale[c * 64, 64].map { |x| MetisGen.f32(x) }) }
        w = blob("#{n}.constants") { parts.values.join }
        at = parts.keys.each_with_index.to_h { |name, i| [name, i * 4 * PW] }
        loads = { weights: w }
        # a program of the constants in `names` and what the block makes of them
        program = lambda do |names, &body|
          regs = names.each_with_index.to_h { |c, i| [c, 64 + i] }
          dpu = DpuAsm.new(regs)
          body.(dpu)
          [regs.values.map { |r| load_reg(r) } + dpu.finish, names.size]
        end
        constants = ->(core, target, names) { names.each { |c| core.linear(target, w[1], at[c], 4 * PW) } }
        part = ->(from, count, stride) { [[[0, rows, stride], [from, from + count, PW]], [[[1, 0], [rows, 1]], [[count, 1], [1, 0]]]] } # of every row
        q.n.times do |i|
          heads.times do |h|
            tag = "#{n}.#{i}.#{h}"
            qi, ki, vi, di = [q, k, v, d].map { |x| image(x, i) }
            scores = buffer("#{tag} scores", rows * words * 2 * PW)
            probs = buffer("#{tag} weights", rows * (words + 2) * PW)
            (0...words).step(8) do |c0|
              outs = [8, words - c0].min
              tiles = groups(qb, outs) or raise Error, "#{n}: heads of #{qb * 64} channels"
              names = keys % 64 != 0 && c0 + outs == words ? %i[scale mask] : %i[scale]
              code, init = program.(names) do |dpu|
                outs.times do |o|
                  last = o == outs - 1
                  if last && names.size == 2 then dpu.push_op(:add, :out_f16, dpu.mul(:mvm, :scale), :mask, last:)
                  else dpu.push_op(:mul, :out_f16, :mvm, :scale, last:)
                  end
                end
              end
              turned = buffer("#{tag} keys from #{c0 * 64}", qb * outs * 4096)
              step("#{tag} scores from #{c0 * 64}", [qi.buf, ki.buf, turned, scores, w[1]], loads, tiles: ALL) do |core|
                transpose(core, ki, h * qb, qb, c0, outs, turned)
                weights(turned, tiles, outs)[1].(core, 0)
                writes = part.(c0 * 2, outs * 2, words * 2 * PW)
                multiply(core, qi.buf, pixels(qi, h * qb, qb), scores, writes, tiles, outs, rows, code, init) { constants.(core, :m_ifd_1, names) }
              end
              loads = {}
            end
            softmax(tag, scores, probs, rows, words, program, w[1], constants)
            (0...vb).step(8) do |c0|
              outs = [8, vb - c0].min
              tiles = groups(words, outs) or raise Error, "#{n}: #{keys} keys"
              names = [:back, *Array.new(outs) { |c| :"out#{c0 + c}" }]
              code, init = program.(names) do |dpu|
                inverse = dpu.mov(:in1_f16)
                outs.times { |c| dpu.push_op(:mul, :out_i8, dpu.mul(dpu.mul(:mvm, :back), inverse), :"out#{c0 + c}", last: c == outs - 1) }
              end
              step("#{tag} from #{c0}", [probs, vi.buf, di.buf, w[1]], tiles: ALL) do |core|
                values(core, vi, h * vb + c0, tiles, outs)
                reads = part.(0, words, (words + 2) * PW)
                multiply(core, probs, reads, di.buf, pixels(di, h * vb + c0, outs), tiles, outs, rows, code, init) do
                  constants.(core, :m_ifd_1, names)
                  core.scan(:m_ifd_1, probs, *part.(words, 2, (words + 2) * PW))
                end
              end
            end
          end
        end
      end

      # The words of `c` channel blocks from `from` on of every pixel.
      def pixels(v, from, c)
        size = v.h * v.w
        [[[v.n0 * size, (v.n0 + v.n) * size, v.pixel], [v.off + from, v.off + from + c, PW]], [[[1, 0], [v.n * size, 1]], [[c, 1], [1, 0]]]]
      end

      # Rows of scores -> int8 numerators, 127 exp(score - the row's maximum), then as fp16 1 / their float sum (one Newton step).
      def softmax(tag, scores, probs, rows, words, program, consts, constants)
        names = %i[exp0 exp1 inv0 inv1 one two]
        code, init = program.(names) do |dpu|
          tops = []
          words.times { |j| tops[j % 5] = tops[j % 5] ? dpu.max(tops[j % 5], :in0_f16) : dpu.mov(:in0_f16) }
          top = dpu.max_reduce(tops.reduce { |x, y| dpu.max(x, y) })
          sum = nil
          words.times do
            y = dpu.sub(top, :in0_f16)
            e = dpu.add(dpu.lut(y, :exp0), dpu.lut(y, :exp1))
            sum = sum ? dpu.add(sum, e) : e
            dpu.push_op(:mul, :out_i8, e, :one)
          end
          sum = dpu.add_reduce(sum)
          x = dpu.add(dpu.lut(sum, :inv0), dpu.lut(sum, :inv1))
          dpu.push_op(:mul, :out_f16, x, dpu.sub(:two, dpu.mul(sum, x)), last: true)
        end
        step("#{tag} softmax", [scores, probs, consts]) do |core|
          core.scan(:d_ifd_0, scores, [[0, rows, words * 2 * PW], [0, 1, 0], [0, words * 2, PW]], [[[1, 0], [rows, 1]], [[1, 0], [2, 0]], [[words * 2, 1], [1, 0]]])
          core.cmd(:d_dwpu, :bypass)
          core.cmd(:d_iau, :bypass)
          constants.(core, :d_ifd_1, names)
          run_dpu(core, :d_dpu, code, init, rows)
          core.linear(:d_odr, probs, 0, probs.bytes, produce: [:sw])
          core.done(:d_odr)
        end
      end

      # An image's pixels as weights (#order) in `to`: inputs are channels, outputs are pixels from 64 c0 on (those past the last are 0).
      # Only a write can transpose: 64 words by 64 bytes at a time.
      def transpose(core, v, from, count, c0, outs, to)
        first = v.n0 * v.h * v.w
        reads = [[[first + c0 * 64, first + v.h * v.w, v.pixel], [v.off + from, v.off + from + count, PW]],
                 [[[64, 1], [outs, 64]], [[1, 0], [count, 1]]]]
        writes = [[[0, outs, PW], [0, count * 64, outs * PW], [0, 1, PW]],
                  [[[1, 0], [outs, 1]], [[64, 1], [count, 64]], [[1, 0], [1, 0]]]]
        move(core, v, reads, to, writes, outs * count * 64, transpose: 1)
      end

      # The IMC's tiles the other way round: inputs are pixels, outputs are `outs` channel blocks from `from` on.
      def values(core, v, from, tiles, outs)
        first = v.n0 * v.h * v.w
        at = first
        tiles.each_with_index do |(set, col, count), g|
          core.scan(:m_ifd_w, v.buf, [[at, first + v.h * v.w, v.pixel], [v.off + from, v.off + from + outs, PW]],
                    [[[1, 0], [count * 64, 1]], [[outs, 1], [1, 0]]])
          core.cmd(:m_mvmprg, :standard, produce: g == tiles.size - 1 ? [:m_mvmexe] : [], a_s: set, a_u_pw: 0, a_t_pw: col, wb_u_pw: count - 1,
                                         wb_t_pw: outs - 1)
          at += count * 64
        end
      end

      # x -> ob channel blocks of d from o0 on, through the IMC. `yield`: the weights, [icr ob, words, 64 inputs, 64 outputs]. As many
      # output blocks at once as the array holds.
      def imc(op, name, x, d, k, ob, o0, phase: [1, 0, 0], b: op.a["b"], &weights)
        if k.bias == 1 && k.sh > 1 && x.n > 1 && x.h % k.sh != 0 # the next image is not a step below the last row (input_pixels)
          return x.n.times { |i| imc(op, name, image(x, i), image(d, i), k, ob, o0, phase:, b:, &weights) }
        end
        most = (8 / k.icr).downto(1).find { |t| groups(k.words, t * k.icr) } or raise Error, "#{name}: #{k.words} input words an output pixel"
        packed = nil
        (0...ob).step(most) do |c0|
          c1 = [c0 + most, ob].min
          tiles = groups(k.words, (c1 - c0) * k.icr)
          code, init, params = chain_program(op, k.icr, o0 + c0, c1 - c0, b, d.dtype)
          w = blob("#{name}.#{c0}") do
            packed ||= cached("_stream_#{name}", &weights).data
            order(packed, tiles, k, ob, c0, c1) + params
          end
          imc_step(c0.zero? ? name : "#{name} from #{c0}", x, d, k, tiles, (c1 - c0) * k.icr, o0 + c0, phase, w, params.bytesize, code, init)
        end
      end

      # Where the IMC holds `words` x `outs` tiles: groups of up to 8 input words, [set, first output column, words]. nil: no room.
      def groups(words, outs)
        a_set = 8 / outs
        list = (0...words).step(8).each_with_index.map { |r, g| [g / a_set, g % a_set * outs, [words - r, 8].min] }
        list if list[-1][0] < SETS && (list.size == 1 || (list.size + 1) * outs <= 160)
      end

      # The weights as the IMC takes them: group by group, an input's line of every output column.
      def order(w, tiles, k, ob, c0, c1)
        columns = (0...k.icr).flat_map { |r| (c0...c1).map { |c| (r * ob + c) * k.words * 64 * 64 } }
        out = String.new(capacity: k.words * columns.size * 4096, encoding: Encoding::BINARY)
        line = 0
        tiles.each do |_, _, rows|
          (rows * 64).times do
            columns.each { |at| out << w[at + line * 64, 64].pack("c*") }
            line += 1
          end
        end
        out
      end

      def imc_step(name, x, d, k, tiles, outs, o0, (stride, py, px), w, params, code, init)
        # the convolution's own output, one of stride x stride phases of d
        oh = d.h / stride
        ow = -(-(d.w / stride) / k.icr)
        pixels = x.n * oh * ow
        ob = outs / k.icr
        step(name, [x.buf, d.buf, w[1]], { weights: w }, words: pixels * [k.words, tiles.size * outs, outs * d.words, code.size - init].max, tiles:,
                                                         program: weights(w[1], tiles, outs)) do |core, bank|
          from = x.off + k.from
          pixel_dims, pixel_loops = input_pixels(x, k, oh, ow)
          dims = pixel_dims + [[from, from + k.ci, PW]]
          loops = pixel_loops + [[[k.ci + k.bias, 1], [1, 0]]]
          if k.bias == 1 # the word after the last block has to be padded, which the last dim does not do
            dims << [0, 1, PW]
            loops << [[1, 0], [1, 0]]
          end
          dw = d.words
          writes = [[[d.n0, d.n0 + d.n, d.h * d.w * d.pixel], [py, d.h, d.w * d.pixel], [px, d.w, d.pixel],
                     [(d.off + o0) * dw, (d.off + o0 + ob) * dw, PW]],
                    [[[1, 0], [d.n, 1]], [[1, 0], [oh, stride]], [[k.icr, stride], [ow, k.icr * stride]], [[ob * dw, 1], [1, 0]]]]
          multiply(core, x.buf, [dims, loops], d.buf, writes, in_bank(tiles, bank), outs, pixels, code, init, pad: k.bias == 1 ? -128 : k.pad_val) do
            core.linear(:m_ifd_1, w[1], w[2] - params, params)
          end
        end
      end

      # What fills the IMC's `tiles` (#groups), `outs` output words wide, from the head of buffer w: [outs, -> (core, bank)].
      def weights(w, tiles, outs)
        [outs, lambda do |core, bank|
          at = 0
          tiles.each_with_index do |(set, col, rows), g|
            bytes = rows * outs * 4096
            core.linear(:m_ifd_w, w, at, bytes)
            at += bytes
            core.cmd(:m_mvmprg, :standard, produce: g == tiles.size - 1 ? [:m_mvmexe] : [], a_s: bank + set, a_u_pw: 0, a_t_pw: col,
                                           wb_u_pw: rows - 1, wb_t_pw: outs - 1)
          end
        end]
      end

      def in_bank(tiles, bank) = tiles.map { |set, col, rows| [bank + set, col, rows] }

      # `pixels` times the input words of `reads` through the tiles, then the DPU's program; `yield`: the commands that feed its constants.
      def multiply(core, from, reads, to, writes, tiles, outs, pixels, code, init, pad: 0)
        core.scan(:m_ifd_0, from, *reads, pad:)
        exe = core.program(:m_mvmexe, tiles.map { |set, col, rows| { a_s: set, a_u_pw: 0, a_t_pw: col, wb_u_pw: rows - 1, wb_t_pw: outs - 1 } })
        core.cmd(:m_mvmexe, :standard, consume: [:m_mvmprg], loop_start: exe, loop_len: tiles.size, loop_iter: pixels)
        if tiles.size == 1 then core.cmd(:m_iau, :bypass)
        else
          sum = accumulate(tiles.size, outs)
          core.cmd(:m_iau, :standard, loop_start: core.program(:m_iau, sum), loop_len: sum.size, loop_iter: pixels)
        end
        yield
        run_dpu(core, :m_dpu, code, init, pixels)
        core.scan(:m_odr, to, *writes, produce: [:sw])
        core.done(:m_odr)
      end

      # The dims of what is read around an output pixel, but for the channels. There are 4 at most, so a 1x1 kernel with a bias
      # word walks the images' pixels, or their rows, as one image's.
      def input_pixels(x, k, oh, ow)
        if k.bias.zero?
          [[[x.n0, x.n0 + x.n, x.h * x.w * x.pixel], [-k.pad, x.h, x.w * x.pixel], [-k.pad, x.w, x.pixel]],
           [[[1, 0], [x.n, 1]], [k.copies > 1 ? [k.copies, 0] : [k.kh, 1], [oh, k.sh]], [[k.kw, 1], [ow, k.sw]]]]
        elsif k.sh == 1
          image = x.h * x.w
          [[[x.n0 * image, (x.n0 + x.n) * image, x.pixel]], [[[k.copies, 0], [x.n * image, 1]]]]
        else
          [[[x.n0 * x.h, (x.n0 + x.n) * x.h, x.w * x.pixel], [0, x.w, x.pixel]], [[[k.copies, 0], [x.n * oh, k.sh]], [[1, 0], [ow, k.sw]]]]
        end
      end

      # m_iau: the groups' partial sums, `outs` words each, one group after another.
      def accumulate(groups, outs)
        n = groups * outs
        op = ->(opcode, dst, a, b) { { opcode:, rfs: 0, dst:, src0: a, src1: b } }
        Array.new(outs) { |i| op.(1, i, 10, i) } + (outs...n).map { |i| op.(4, i % 8, (i - outs) % 8, 10) } +
          Array.new(outs) { |i| op.(1, i == outs - 1 ? 9 : 8, (n - outs + i) % 8, i == outs - 1 ? 9 : 8) }
      end

      # The DPU's program for a pixel's icr x blocks words, [mul m] [add b] [relu] [min clip_hi] [lut] [mul post], and what it streams:
      # returns [code, init instructions, bytes].
      def chain_program(op, icr, o0, blocks, b, dtype)
        a = op.a
        stream, code = OUT.fetch(dtype)
        block = ->(v, i) { f32_word(v.data[(o0 + i) * 64, 64] || []) }
        count = icr * blocks
        m = Array.new(blocks) { |i| block.(a["m"], i) }
        bs = b ? Array.new(blocks) { |i| block.(b, i) } : []
        plain = !Lower.truthy(a["relu"]) && a["clip_hi"].nil? && a["lut"].nil? && a["post"].nil?
        if plain # one instruction a word: m in the wide register file, b in the other
          init = m.each_index.map { |i| load_reg(64 + i) } + bs.each_index.map { |i| load_reg(32 + i) }
          body = Array.new(count) do |j|
            dst = code + (j == count - 1 ? LAST : 0)
            f = two(:mul, dst, 0, 64 + j % blocks)
            b ? f.merge(format: :three_input_op, opcode: DpuAsm::OPS[:fma][0], src2: 32 + j % blocks) : f
          end
          return [init + body, init.size, (m + bs).join]
        end
        regs, data = {}, []
        const = lambda do |name, bytes|
          regs[name] = 64 + regs.size
          data << bytes
        end
        m.each_with_index { |v, i| const.(:"m#{i}", v) }
        bs.each_with_index { |v, i| const.(:"b#{i}", v) }
        const.(:zero, f32_word([0.0] * 64)) if Lower.truthy(a["relu"])
        const.(:hi, f32_word([a["clip_hi"].to_f] * 64)) if a["clip_hi"]
        const.(:lut, a["lut"].table.data.pack("e*")) if a["lut"]
        blocks.times { |i| const.(:"p#{i}", block.(a["post"], i)) } if a["post"]
        dpu = DpuAsm.new(regs)
        count.times do |j|
          i = j % blocks
          last = j == count - 1
          v = dpu.mul(:mvm, :"m#{i}")
          v = dpu.add(v, :"b#{i}") if b
          v = dpu.max(v, :zero) if regs.key?(:zero)
          v = dpu.min(v, :hi) if regs.key?(:hi)
          v = dpu.lut(v, :lut) if regs.key?(:lut)
          a["post"] ? dpu.push_op(:mul, stream, v, :"p#{i}", last:) : dpu.push(stream, v, last:)
        end
        init = regs.values.map { |r| load_reg(r) }
        [init + dpu.finish, init.size, data.join]
      end

      def f32_word(vals) = (vals + [0.0] * (64 - vals.size)).pack("e*")

      # ---- transfers

      # A copy over a queue's two channels; returns those it uses.
      def transfer(core, queue, src, dst, bytes)
        half = (bytes / 2 + PW - 1) / PW * PW
        parts = bytes < 4096 ? [[0, bytes]] : [[0, half], [half, bytes - half]]
        parts.zip(QUEUES[queue]).map do |(off, n), ch|
          core.dma(ch, [[[src[0], src[1] + off], [dst[0], dst[1] + off], n]])
          ch
        end
      end

      def tasks(plan)
        core = Core.new
        busy = {}
        busy_steps = 0
        plan.each do |event, what, step|
          case event
          when :load
            from, buf, bytes = step.loads[what]
            busy[what] = transfer(core, what, from, [:l1, buf.at], bytes)
          when :wait then busy.delete(what).each { |ch| core.poll(ch) }
          when :fill then what.program.(core, what.bank)
          when :run
            core.step(busy_steps.positive?) { what.emit.(core, what.bank) }
            busy_steps += 1
          when :finish
            core.finish
            busy_steps -= 1
          end
        end
        core.tasks
      end
    end
  end
end
