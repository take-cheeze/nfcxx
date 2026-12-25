#!/usr/bin/env ruby
# frozen_string_literal: true

# Planner of multi-row transformer launches on XDNA2 (AIE2P, 8 x 4 cores): an op list -> the plan that
# tools/xdna-llm/rows_design.py builds and runs.  docs/notes/uop-xdna-chain.md
#
# A launch runs a list of ops on NT tokens.  Every matrix is split by rows over the 32 cores; a core keeps its own rows of
# the residual stream; everything else goes through DDR and is broadcast.  The cores' program is the same for every op
# list: it runs records from the launch's config piece.  A record is
#   rep x (matmul of `groups` 16-row groups a core over `nk` input slices, then any of: residual, add, norm, swiglu, output)
# in this order; lower() folds the ops into records, layout() fits the buffers in a core's 64 KB, steps() derives the DDR
# transfers.
#
# Ops: [:matmul, name, k, n]  x [k] -> [n], int4 or int8 weights (the spec's bits)
#      [:residual, gain]      stream += rmsnorm(x) * gain
#      [:add]                 stream += x
#      [:norm, gain]          x = rmsnorm(stream) * gain
#      [:swiglu]              x = silu(x[0...n/2]) * x[n/2..]
#      [:output]              x goes to the host
require "json"

module UopGen
  module XdnaChain
    COLS = 8
    CORES = 4 # a column
    NCORE = COLS * CORES
    ROWS = 16 # a group: the rows that a weight chunk holds
    NCOL = NCORE * ROWS
    PIECE = 512 # fp32 words of a broadcast object
    F32 = 4
    # a core's data memory, and what every core program puts there
    CORE_BYTES = 65_536
    STACK = 0xB40
    RODATA = 324 # .data of the kernels
    VIN_DEPTH = 3
    FIFO_DEPTH = 2
    # the op table: words of the config piece
    MAX_RECS = 8
    FIELDS = %i[rep nk groups residual rgain add norm ngain swiglu output].freeze
    CFG_WORDS = 16 * ((1 + MAX_RECS * FIELDS.size + 15) / 16)
    # time model: the weight stream, and the cores' serial work per token and output element (fitted to
    # tools/xdna-llm's launches)
    WEIGHT_BW = 52.9e9
    SERIAL_S = 1.28e-9

    class Unplannable < StandardError; end

    Rec = Struct.new(:rep, :nk, :groups, :residual, :rgain, :add, :norm, :ngain, :swiglu, :output, :matrix, :k, :n, :src, :dst,
                     keyword_init: true)

    module_function

    def fail!(msg) = raise(Unplannable, msg)

    # spec: {hid:, input: width of the host's input or nil, gains: at most this many a launch, bits: of a weight (4), eps: of the rmsnorms
    # (1e-6), kinds: {name => ops}}
    def lower(spec, kind)
      recs = []
      gains = []
      gain = lambda do |g|
        gains << g unless gains.include?(g)
        gains.index(g)
      end
      order = %i[matmul residual add norm swiglu output]
      last = order.size
      width = nil # of x; nil: consumed
      held = nil # the matmul whose result is still only in the accumulators
      add = lambda do |op|
        pos = order.index(op)
        if pos <= last || op == :matmul
          recs << Rec.new(rep: 1, nk: 0, groups: 0, residual: 0, rgain: 0, add: 0, norm: 0, ngain: 0,
                         swiglu: 0, output: 0, n: 0)
        end
        last = pos
        recs.last
      end
      spec[:kinds].fetch(kind).each_with_index do |(op, *a), i|
        fail!("#{kind}: nothing takes #{held}'s result before #{op}") if held && %i[matmul norm].include?(op)
        held = nil
        case op
        when :matmul
          name, k, n = a
          src = i.zero? ? spec[:input] : width
          fail!("#{kind}: #{name} takes #{k}, its input has #{src.inspect}") unless src == k
          fail!("#{kind}: #{name}'s #{n} rows do not divide among #{NCORE} cores in groups of #{ROWS}") unless (n % NCOL).zero?
          r = add.call(op)
          r.matrix, r.k, r.n = name, k, n
          width = n
          held = name
        when :residual
          fail!("#{kind}: a residual of #{width.inspect}, the stream has #{spec[:hid]}") unless width == spec[:hid]
          r = add.call(op)
          fail!("#{kind}: a residual must follow a matmul") unless r.matrix
          r.residual, r.rgain = 1, gain.call(a[0])
          width = nil
        when :add
          fail!("#{kind}: an add of #{width.inspect}, the stream has #{spec[:hid]}") unless width == spec[:hid]
          r = add.call(op)
          fail!("#{kind}: an add must follow a matmul") unless r.matrix && r.residual.zero?
          r.add = 1
          width = nil
        when :norm
          r = add.call(op)
          r.norm, r.ngain = 1, gain.call(a[0])
          width = spec[:hid]
        when :swiglu
          r = add.call(op)
          fail!("#{kind}: swiglu must follow a matmul") unless r.matrix && (r.residual + r.add + r.norm).zero?
          fail!("#{kind}: swiglu of #{r.n} rows: not pairs of groups") unless (r.n % (2 * NCOL)).zero?
          r.swiglu = 1
          width /= 2
        when :output
          r = add.call(op)
          fail!("#{kind}: output must follow a matmul") unless r.matrix && (r.residual + r.add + r.norm + r.swiglu).zero?
          r.output = 1
          width = nil
        else fail!("#{kind}: unknown op #{op}")
        end
      end
      fail!("#{kind}: nothing takes #{held}'s result") if held
      fail!("#{kind}: #{recs.size} records, the table holds #{MAX_RECS}") if recs.size > MAX_RECS
      fail!("#{kind}: #{gains.size} gains, a core keeps #{spec[:gains]}") if gains.size > spec[:gains]
      [recs, gains]
    end

    # a core's bytes without the accumulators, for nt tokens and kc-column weight chunks
    def fixed_bytes(spec, nt, kc)
      gh = spec[:hid] / NCOL
      chunk = chunk_bytes(spec, kc)
      slice = kc * nt * 2 * 9 / 8 # the input slice as a hi + lo pair of bfp16
      STACK + RODATA + VIN_DEPTH * PIECE * F32 + FIFO_DEPTH * (chunk + ROWS * F32) + CFG_WORDS * 4 + nt * F32 +
        gh * nt * ROWS * F32 + spec[:gains] * gh * ROWS * F32 + slice
    end

    # the fewest parts of a matrix (groups a core each) that fit ga groups of accumulators
    def split(rec, ga)
      g = rec.n / NCOL
      return (g <= ga ? [1, g] : nil) if rec.residual + rec.add == 1 # one step on the whole vector

      parts = (1..g).find { |p| (g % p).zero? && g / p <= ga && (rec.swiglu.zero? || (g / p).even?) }
      parts && [parts, g / parts]
    end

    # every way to run the spec with nt tokens, best first: [{kc:, ga:, recs: {kind => [recs, gains]}, time: {kind => s}}]
    def layouts(spec, nt)
      fail!("weights of #{bits(spec)} bits: 4 or 8") unless [4, 8].include?(bits(spec))
      fail!("the stream's #{spec[:hid]} do not divide among #{NCOL}") unless (spec[:hid] % NCOL).zero?
      # sums are exchanged 16 tokens at a time; an input piece holds whole 8-column blocks of every token
      fail!("#{nt} tokens: 16, 32, 64 or 128") unless [16, 32, 64, 128].include?(nt)
      [512, 256, 128].filter_map do |kc|
        lowered = spec[:kinds].keys.to_h { |k| [k, lower(spec, k)] }
        mats = lowered.values.flat_map(&:first).select(&:matrix)
        next unless mats.all? { |r| (r.k % kc).zero? }

        ga = (CORE_BYTES - fixed_bytes(spec, nt, kc)) / (nt * ROWS * F32)
        next unless ga.positive? && mats.all? { |r| split(r, ga) }

        mats.each do |r|
          r.rep, r.groups = split(r, ga)
          r.nk = r.k / kc
        end
        l = { nt: nt, kc: kc, ga: mats.map(&:groups).max, recs: lowered }
        l[:time] = lowered.to_h { |k, (recs, _)| [k, time(spec, l, recs)] }
        l
      end.sort_by { |l| l[:time].values.sum }
    end

    def bits(spec) = spec[:bits] || 4
    def chunk_bytes(spec, kc) = ROWS * kc * bits(spec) / 8 + ROWS * F32
    def weight_bytes(spec, l, recs) = recs.sum { |r| r.rep * r.groups * r.nk } * NCORE * chunk_bytes(spec, l[:kc])

    # seconds: the weights stream in, and stall while the cores do the element-wise work between matmuls
    def time(spec, l, recs)
      serial = recs.sum { |r| (r.swiglu * r.n) + ((r.residual + r.add + r.norm) * spec[:hid]) }
      weight_bytes(spec, l, recs) / WEIGHT_BW + SERIAL_S * serial / 2 * l[:nt] / 2
    end

    def config(l, recs)
      cfg = [recs.size]
      FIELDS.each do |f|
        v = recs.map { |r| f == :output ? r.output * r.groups * l[:nt] : r[f] } # output: objects
        cfg.concat(v + [0] * (MAX_RECS - v.size))
      end
      cfg + [0] * (CFG_WORDS - cfg.size)
    end

    def xw(l, k) = k * l[:nt] / 2 # fp32 words of a matmul's bf16 input

    # DDR (fp32 words): the stream, the host's input right after it (one transfer), scratch, the output
    def arena(spec, l)
      a = { stream: 0 }
      top = spec[:hid] * l[:nt]
      a[:input] = top
      top += xw(l, spec[:input] || 0)
      a[:scratch] = top
      a
    end

    # [transfers of a group that must finish before the next group starts], as [op, buffer, offset, words, ...]:
    #   [:fill, :w | :a, offset, n]        broadcast n words
    #   [:drain, offset, per, blocks, stride]  per words from every core, core-major; blocks > 1: 16 words a core and block,
    #                                          the blocks a stride apart
    def steps(spec, l, kind, head_words)
      recs, = l[:recs][kind]
      ar = arena(spec, l)
      top = ar[:scratch]
      alloc = lambda do |n|
        top += n
        top - n
      end
      sp = l[:nt] / 16
      groups = [[]]
      put = lambda do |t|
        groups << [] if t[0] == :fill && groups.last.any? { |x| x[0] == :drain }
        prev = groups.last.last
        if t[0] == :fill && prev && prev[0] == :fill && prev[1] == t[1] && prev[2] + prev[3] == t[2]
          prev[3] += t[3] # one transfer
        else
          groups.last << t
        end
      end
      sums = lambda do
        off = alloc.call(sp * PIECE)
        put.call([:drain, off, ROWS, sp, PIECE])
        put.call([:fill, :a, off, sp * PIECE])
      end
      put.call([:fill, :w, 0, head_words])
      put.call([:fill, :a, ar[:stream], spec[:hid] * l[:nt]])
      x = ar[:input]
      out = nil
      recs.each do |r|
        sep = r.output == 1 # its parts come out one by one
        (sep ? 1 : r.rep).times { put.call([:fill, :a, x, xw(l, r.k)]) } if r.matrix
        sums.call if r.residual == 1
        if r.norm == 1
          sums.call
          x = alloc.call(xw(l, spec[:hid]))
          put.call([:drain, x, xw(l, spec[:hid]) / NCORE, 1, 0])
        end
        if r.swiglu == 1
          x = alloc.call(xw(l, r.n / 2))
          put.call([:drain, x, xw(l, r.n / 2) / NCORE, 1, 0])
        end
        next unless sep

        out = [r, x]
        per = r.groups * ROWS * l[:nt]
        r.rep.times do |j|
          put.call([:fill, :a, x, xw(l, r.k)]) if j.positive?
          put.call([:drain, [:out, j * per * NCORE], per, 1, 0])
        end
      end
      put.call([:drain, ar[:stream], spec[:hid] / NCORE * l[:nt], 1, 0])
      [groups, top, out ? out[0].n * l[:nt] : 0]
    end

    def plan(spec, nt)
      l = layouts(spec, nt).first or fail!("#{nt} tokens do not fit a core")
      gh = spec[:hid] / NCOL
      gain_pieces = (spec[:gains] * spec[:hid] + PIECE - 1) / PIECE
      head = (1 + gain_pieces) * PIECE
      st = spec[:kinds].keys.to_h { |k| [k, steps(spec, l, k, head)] }
      out = st.values.map { |s| s[1] }.max # the same place for every kind
      kinds = st.to_h do |k, (groups, _, _)|
        recs, gains = l[:recs][k]
        fixed = groups.map { |g| g.map { |t| t[1].is_a?(Array) ? [t[0], out + t[1][1], *t[2..]] : t } }
        mats = recs.select(&:matrix).map { |r| { name: r.matrix, k: r.k, n: r.n, parts: r.rep, pairs: r.swiglu == 1 } }
        [k, { config: config(l, recs), gains: gains, matrices: mats, weight_bytes: weight_bytes(spec, l, recs), steps: fixed,
              output: st[k][2], host_input: spec[:kinds][k][0][0] == :matmul, us: (l[:time][k] * 1e6).round }]
      end
      { nt: nt, bits: bits(spec), eps: spec[:eps] || 1e-6, kc: l[:kc], ga: l[:ga], gh: gh, hid: spec[:hid], input: spec[:input] || 0, max_gains: spec[:gains],
        gain_pieces: gain_pieces, head_words: head, stream_pieces: spec[:hid] * nt / PIECE, cfg_words: CFG_WORDS,
        max_recs: MAX_RECS, stack: STACK, core_bytes: fixed_bytes(spec, nt, l[:kc]) + l[:ga] * nt * ROWS * F32,
        a_stream: 0, a_input: arena(spec, l)[:input], a_out: out, arena: out + st.values.map(&:last).max, kinds: kinds,
        **(spec[:model] ? { model: spec[:model] } : {}) }
    end

    # PLaMo 3 2B: a launch is a layer after its attention, up to the next layer's queries, keys and values
    PLAMO3 = begin
      mlp = [[:matmul, "o", 3072, 2560], [:residual, "post_mixer"], [:norm, "pre_mlp"], [:matmul, "gu", 2560, 20_480],
             [:swiglu], [:matmul, "d", 10_240, 2560], [:residual, "post_mlp"], [:norm, "next"]]
      qkv = [[:matmul, "qkv", 2560, 4096], [:output]]
      { hid: 2560, input: 3072, gains: 4,
        kinds: { "rfirst" => [[:norm, "next"]] + qkv, "rmid" => mlp + qkv,
                 "rlast" => mlp + [[:matmul, "head", 2560, 107_520], [:output]] } }.freeze
    end
    SPECS = { "plamo3" => PLAMO3 }.freeze

    # a pre-norm decoder's launches (Llama, Qwen3): q, kv, inter: the widths of the queries, of the keys, of the gate; the
    # vocabulary padded to a multiple of 4 groups a core (251 groups, Llama 3.2's, would only split into 251 parts)
    def layers_spec(hid:, q:, kv:, inter:, vocab:, bits:, eps:)
      vocab = (vocab + 4 * NCOL - 1) / (4 * NCOL) * 4 * NCOL
      mlp = [[:matmul, "o", q, hid], [:add], [:norm, "mlp"], [:matmul, "gu", hid, 2 * inter], [:swiglu],
             [:matmul, "d", inter, hid], [:add], [:norm, "next"]]
      qkv = [[:matmul, "qkv", hid, q + 2 * kv], [:output]]
      { hid: hid, input: q, gains: 2, bits: bits, eps: eps,
        kinds: { "rfirst" => [[:norm, "next"]] + qkv, "rmid" => mlp + qkv,
                 "rlast" => mlp + [[:matmul, "head", hid, vocab], [:output]] } }
    end

    # from its Hugging Face config
    def decoder(c, bits)
      h, i, nh = c.values_at("hidden_size", "intermediate_size", "num_attention_heads")
      hd = c["head_dim"] || h / nh
      fail!("hidden_act #{c["hidden_act"]}") unless c["hidden_act"] == "silu"
      fail!("matmuls with a bias") if c["attention_bias"] || c["mlp_bias"]
      layers_spec(hid: h, q: nh * hd, kv: (c["num_key_value_heads"] || nh) * hd, inter: i, vocab: c["vocab_size"], bits: bits,
                  eps: c["rms_norm_eps"] || 1e-6)
    end

    # a named spec, a model's config.json or its ONNX graph (int8 weights), or a file: {"hid":, "input":, "gains":, "bits":, "eps":, "kinds": {name: [["matmul", name, k, n], ..]}}
    def spec(name)
      return SPECS[name] if SPECS.key?(name)

      if name.end_with?(".onnx")
        require_relative "xdna_chain_onnx"
        m = XdnaChainOnnx.import(name)
        return m[:spec].merge(model: m[:model])
      end
      j = JSON.parse(File.read(name))
      return decoder(j, 8) if j.key?("hidden_size")

      { hid: j["hid"], input: j["input"], gains: j["gains"], bits: j["bits"] || 4, eps: j["eps"] || 1e-6,
        kinds: j["kinds"].transform_values { |ops| ops.map { |op, *a| [op.to_sym, *a] } } }
    end
  end
end

if $PROGRAM_NAME == __FILE__
  abort "usage: xdna_chain.rb #{UopGen::XdnaChain::SPECS.keys.join("|")}|SPEC.json|config.json|MODEL.onnx TOKENS > plan.json" unless ARGV.size == 2
  begin
    puts JSON.generate(UopGen::XdnaChain.plan(UopGen::XdnaChain.spec(ARGV[0]), Integer(ARGV[1])))
  rescue UopGen::XdnaChain::Unplannable => e
    abort "xdna_chain.rb: #{e.message}"
  end
end
