# frozen_string_literal: true

# A decoder's ONNX graph -> a spec of xdna_chain.rb and the names of its weights.  docs/notes/uop-xdna-chain.md
#
# The form is that of ONNX Runtime GenAI's exporter (onnx-community's decoders on the Hugging Face Hub): attention is one
# com.microsoft::GroupQueryAttention a layer, the norms are SimplifiedLayerNormalization, alone or fused with the residual
# add before them (SkipSimplifiedLayerNormalization).  The walk follows the residual stream from the embedding to the
# logits; the NPU gets what is between two attentions, tools/xdna-llm/decoder_xdna.py does the attention on the host.
# Nothing is guessed: an unknown op, attribute or shape on the way, or an op beside it that reads any of its values,
# is an error.
require_relative "../expr"
require_relative "onnx_model"
require_relative "xdna_map"

module UopGen
  module XdnaChainOnnx
    OM = OnnxModel
    FLOATS = [OM::FLOAT, OM::FLOAT16].freeze

    module_function

    def import(path) = Importer.new(OM.load(path).graph).run

    class Importer
      def initialize(graph)
        @g = graph
        skip_plain
        @by = {} # value -> the node that makes it
        @uses = Hash.new { |h, k| h[k] = [] }
        @const = graph.initializers.dup
        graph.nodes.each do |n|
          n.outputs.each { |o| @by[o] = n unless o.empty? }
          n.inputs.uniq.each { |i| @uses[i] << n unless i.empty? }
          @const[n.outputs[0]] = n["value"] if n.op_type == "Constant" && n["value"].is_a?(OM::Tensor)
        end
        @outs = graph.outputs.map(&:name)
        @seen = {}.compare_by_identity
        @epss = []
      end

      # between fp16 and fp32: nothing to do here, the cores hold the stream in fp32.  And the clip to fp16's range that an
      # fp16 export has after every add: a stream that leaves it is not clipped here
      def skip_plain
        outs = @g.outputs.map(&:name)
        ints = @g.inputs.reject { |i| FLOATS.include?(i.dtype) }.map(&:name)
        as = {}
        @g.nodes.each { |n| n.inputs.map! { |i| as.fetch(i, i) } }
        gone = @g.nodes.select do |n|
          n.inputs.map! { |i| as.fetch(i, i) } # the graph's nodes are in the order of their use
          next if outs.include?(n.outputs[0]) || ints.include?(n.inputs[0])
          next unless (n.op_type == "Cast" && FLOATS.include?(n["to"])) || (n.op_type == "Clip" && wide?(n))

          as[n.outputs[0]] = n.inputs[0]
        end
        @g.nodes.reject! { |n| gone.any? { |x| x.equal?(n) } }
      end

      def wide?(n)
        lo, hi = n.inputs[1, 2].to_a.map { |i| scalar(@g.initializers[i]) }
        n.attrs.empty? && lo && hi && lo <= -64_000 && hi >= 64_000
      end

      # the number in a tensor of one, nil: it is not that
      def scalar(t)
        return unless t && t.size == 1

        case t.dtype
        when OM::FLOAT then t.data.unpack1("e")
        when OM::FLOAT16
          u = t.data.unpack1("v")
          e = (u >> 10) & 31
          return if e == 31

          m = (u & 1023) / 1024.0
          (u >> 15 == 1 ? -1 : 1) * (e.zero? ? m * 2.0**-14 : (1 + m) * 2.0**(e - 15))
        end
      end

      def fail!(msg) = raise(XdnaChain::Unplannable, msg)

      def what(n) = "#{n.op_type} #{n.name.empty? ? n.outputs[0] : n.name}"

      # marks a node as part of the model.  attrs: name -> what it may be (nil: anything); others must be absent
      def take(n, attrs = {})
        n.attrs.each do |k, v|
          fail!("#{what(n)}: attribute #{k}") unless attrs.key?(k)
          fail!("#{what(n)}: #{k} = #{v.inspect}") unless attrs[k].nil? || attrs[k].include?(v)
        end
        @seen[n] = true
        n
      end

      # the nodes that read a value: exactly n of them, and the graph does not return it
      def readers(v, n)
        fail!("#{v} is an output of the graph") if @outs.include?(v)
        r = @uses[v]
        fail!("#{v}: #{r.size} readers (#{r.map(&:op_type).join(", ")}), expected #{n}") unless r.size == n
        r
      end

      def ints(v)
        t = @const[v]
        t && t.dtype == OM::INT64 ? t.data.unpack("q<*") : fail!("#{v}: not a constant shape")
      end

      def floats(v, dims, n)
        t = @const[v]
        fail!("#{what(n)}: #{v} is not a constant") unless t
        fail!("#{what(n)}: #{v} has type #{t.dtype}") unless FLOATS.include?(t.dtype)
        fail!("#{what(n)}: #{v} is #{t.dims}, expected #{dims}") unless dims.nil? || t.dims == dims
        t
      end

      # x @ constant -> {name:, t: is the stored tensor [k, n] (to transpose), k:, n:}
      def matmul(n, x)
        fail!("#{what(n)}: expected a MatMul") unless n.op_type == "MatMul" && n.domain.empty?
        take(n)
        fail!("#{what(n)}: #{x} is not its left side") unless n.inputs[0] == x && n.inputs[1] != x
        w = n.inputs[1]
        t = true
        if (p = @by[w]) && p.op_type == "Transpose"
          take(p, { "perm" => [[1, 0]] })
          w = p.inputs[0]
          t = false
        end
        d = floats(w, nil, n).dims
        fail!("#{what(n)}: #{w} is #{d}") unless d.size == 2
        k, m = t ? d : d.reverse
        { name: w, t: t, k: k, n: m }
      end

      def eps(n)
        e = n["epsilon"] || 1e-5
        @epss << e.to_f.round(9)
      end

      NORM = { "epsilon" => nil, "axis" => [-1], "stash_type" => [1] }.freeze

      # the norm of the stream s -> [its output, the gain's name]
      def norm(n, s)
        fail!("#{what(n)}: expected a SimplifiedLayerNormalization") unless n.op_type == "SimplifiedLayerNormalization"
        take(n, NORM)
        fail!("#{what(n)}: does not norm #{s}") unless n.inputs[0] == s
        fail!("#{what(n)}: more than one output") unless n.outputs.reject(&:empty?).size == 1
        eps(n)
        floats(n.inputs[1], [@hid], n)
        [n.outputs[0], n.inputs[1]]
      end

      # the stream s is read by the next add, and by its norm x unless that is fused with the add before
      def check_stream(s, x) = readers(s, @by[x].op_type == "SkipSimplifiedLayerNormalization" ? 1 : 2)

      # s + y and the norm of that -> [normed, the new stream (nil: nothing reads it), the gain's name]
      def add_norm(s, y)
        n, = readers(y, 1)
        fail!("#{what(n)}: does not add #{s} and #{y}") unless n.inputs[0, 2].sort == [s, y].sort
        if n.op_type == "SkipSimplifiedLayerNormalization"
          take(n, NORM)
          eps(n)
          floats(n.inputs[2], [@hid], n)
          fail!("#{what(n)}: a bias") if n.inputs[3..].to_a.any? { |i| !i.empty? }
          fail!("#{what(n)}: outputs #{n.outputs}") unless n.outputs[1, 2].to_a.all?(&:empty?)
          s2 = n.outputs[3]
          return [n.outputs[0], s2 && !s2.empty? ? s2 : nil, n.inputs[2]]
        end
        fail!("#{what(n)}: expected an Add") unless n.op_type == "Add"
        take(n)
        s2 = n.outputs[0]
        nn = @uses[s2].find { |u| u.op_type == "SimplifiedLayerNormalization" } or fail!("#{what(n)}: no norm after it")
        x, gain = norm(nn, s2)
        [x, s2, gain]
      end

      # q or k from its matmul to the attention: an optional norm a head, an optional RotaryEmbedding -> [value, gain, rope]
      def heads(v, width)
        gain = rope = nil
        n, = readers(v, 1)
        if n.op_type == "Reshape"
          take(n, { "allowzero" => [0] })
          hd = ints(n.inputs[1])
          fail!("#{what(n)}: to #{hd}") unless hd.size == 3 && hd[0, 2] == [0, -1] && (width % hd[2]).zero?
          n, = readers(n.outputs[0], 1)
          fail!("#{what(n)}: expected the heads' norm") unless n.op_type == "SimplifiedLayerNormalization"
          take(n, NORM)
          e = (n["epsilon"] || 1e-5).to_f.round(9)
          fail!("#{what(n)}: epsilon #{e}, the host's attention has 1e-6") unless e == 1e-6
          floats(gain = n.inputs[1], [hd[2]], n)
          n, = readers(n.outputs[0], 1)
          fail!("#{what(n)}: expected a Reshape") unless n.op_type == "Reshape"
          take(n, { "allowzero" => [0] })
          fail!("#{what(n)}: to #{ints(n.inputs[1])}") unless ints(n.inputs[1]) == [0, -1, width]
          v = n.outputs[0]
          n, = readers(v, 1)
        end
        if n.op_type == "RotaryEmbedding" && n.domain == "com.microsoft"
          take(n, { "interleaved" => [0], "num_heads" => nil, "rotary_embedding_dim" => [0], "is_packed_batching" => [0],
                    "scale" => [1.0] })
          fail!("#{what(n)}: turns #{n.inputs[0]}, not #{v}") unless n.inputs[0] == v
          pos = n.inputs[1]
          pos = @by[pos].inputs[0] while @by[pos] && %w[Reshape Cast].include?(@by[pos].op_type)
          fail!("#{what(n)}: positions from #{pos}") unless pos == "position_ids" && @g.inputs.any? { |i| i.name == pos }
          rope = n.inputs[2, 2]
          v = n.outputs[0]
          n, = readers(v, 1)
        end
        [v, gain, rope, n]
      end

      # the graph's inputs that a value depends on
      def sources(v, seen = {})
        return [] if v.empty? || seen[v]

        seen[v] = true
        n = @by[v]
        (n ? n.inputs.flat_map { |i| sources(i, seen) } : @g.inputs.map(&:name) & [v]).uniq.sort
      end

      ATTN = { "num_heads" => nil, "kv_num_heads" => nil, "scale" => nil, "local_window_size" => nil, "do_rotary" => [0, 1],
               "rotary_interleaved" => [0], "softcap" => [0.0], "smooth_softmax" => [0], "qk_output" => [0] }.freeze

      # the attention of the normed x -> [its output, the layer's part, shape]
      def attention(x, ms)
        ws = ms.map { |m| [m.outputs[0], matmul(m, x)] }
        paths = ws.map { |v, w| [w, *heads(v, w[:n])] }
        a = paths[0][4]
        fail!("#{what(a)}: expected a GroupQueryAttention") unless a.op_type == "GroupQueryAttention"
        fail!("#{x}: its matmuls go to different ops") unless paths.all? { |p| p[4].equal?(a) }
        take(a, ATTN)
        q, k, v = a.inputs[0, 3].map { |i| paths.find { |p| p[1] == i } or fail!("#{what(a)}: #{i} is not of this layer") }
        nh, nkv = a.attrs.values_at("num_heads", "kv_num_heads")
        fail!("#{what(a)}: #{nh.inspect} heads, #{nkv.inspect} KV heads") unless nh && nkv && (nh % nkv).zero?
        hd = q[0][:n] / nh
        fail!("#{what(a)}: widths #{[q, k, v].map { |p| p[0][:n] }}") unless [q, k, v].map { |p| p[0][:n] } == [nh * hd, nkv * hd, nkv * hd]
        fail!("#{what(a)}: a norm or a rope of the values") if v[2] || v[3]
        fail!("#{what(a)}: only one of q and k is normed") if q[2].nil? != k[2].nil?
        [q, k].each { |p| floats(p[2], [hd], a) if p[2] }
        rope = if a["do_rotary"] == 1
                 fail!("#{what(a)}: two ropes") if q[3] || k[3]
                 a.inputs[7, 2]
               else
                 q[3]
               end
        fail!("#{what(a)}: q and k turn differently") unless a["do_rotary"] == 1 || (q[3] && q[3] == k[3])
        fail!("#{what(a)}: no rope tables") unless rope&.compact&.size == 2
        rope.each { |r| fail!("#{what(a)}: rope table #{r}") unless @const[r] && FLOATS.include?(@const[r].dtype) && @const[r].dims[1..] == [hd / 2] }
        past = a.inputs[3, 2]
        fail!("#{what(a)}: its cache is not an input of the graph") unless past.all? { |i| @g.inputs.any? { |gi| gi.name == i } }
        fail!("#{what(a)}: more inputs") if [a.inputs[9], *a.inputs[11..]].any? { |i| i && !i.empty? }
        # the mask that is added to the scores: like the others not looked at, but it must be one
        bias = a.inputs[10].to_s
        fail!("#{what(a)}: a bias of the scores from #{sources(bias)}") unless bias.empty? || (sources(bias) - %w[attention_mask input_ids]).empty?
        extra = a.outputs[1..].reject(&:empty?)
        fail!("#{what(a)}: #{extra} are read") unless extra.all? { |o| @uses[o].empty? }
        scale = a["scale"].to_f
        win = a["local_window_size"] || -1
        shape = { nh: nh, nkv: nkv, hd: hd, scale: scale.zero? ? hd**-0.5 : scale }
        # a layer's own: Gemma's have two kinds of windows and ropes
        own = { qn: q[2], kn: k[2], window: [win, 0].max, cos: rope[0], sin: rope[1] }
        [a.outputs[0], { "q" => q[0], "k" => k[0], "v" => v[0] }, own, shape]
      end

      # an activation's node -> its expression of x (xdna_map.rb), nil: not one
      def activation(n, x)
        case [n.domain, n.op_type]
        when ["", "Sigmoid"], ["", "Relu"], ["", "Tanh"] then take(n) && [n.op_type.downcase, x]
        when ["", "Gelu"]
          take(n, { "approximate" => %w[none tanh] })
          [n["approximate"] == "tanh" ? "gelu_tanh" : "gelu", x]
        when ["com.microsoft", "FastGelu"] then take(n) && ["gelu_tanh", x]
        when ["com.microsoft", "Gelu"] then take(n) && ["gelu", x]
        when *%w[HardSwish HardSigmoid LeakyRelu Clip Neg Exp].map { |o| ["", o] }
          take(n, { "alpha" => nil, "beta" => nil })
          XdnaMap.from_shared(Expr.from_onnx(n, [x], ->(c) { scalar(@g.initializers[c]) }))
        end
      rescue Expr::Error, XdnaMap::Error => e
        fail!(e.message)
      end

      # the element-wise value v of the matmuls' results names {value => "a"..} -> its expression; nodes: those on the way
      def expr(v, names, nodes)
        return names[v] if names[v]

        n = @by[v] or fail!("#{v}: not of the MLP")
        nodes << n
        fail!("#{what(n)}: more than one input or output") unless n.outputs.size == 1 && (n.inputs.size <= 2 || n.op_type == "Clip")
        if n.op_type == "Mul" && n.domain.empty?
          take(n)
          x, y = n.inputs.map { |i| expr(i, names, nodes) }.sort_by { |e| e.is_a?(Array) ? 0 : 1 }
          return ["silu", y] if x == ["sigmoid", y]

          return ["*", x, y]
        end
        fail!("#{what(n)}: not an activation") unless n.inputs.size == 1 || n.op_type == "Clip"
        activation(n, expr(n.inputs[0], names, nodes)) || fail!("#{what(n)}: not an activation")
      end

      # the MLP of the normed x: one matmul or two (the gate and what it scales), their map, down -> [its output, the
      # matrices, the map]
      def mlp(x)
        ms = @uses[x]
        fail!("#{x}: #{ms.size} readers, expected the MLP's 1 or 2") unless [1, 2].include?(ms.size)
        ms = readers(x, ms.size)
        ws = ms.map { |m| matmul(m, x) }
        outs = ms.map { |m| m.outputs[0] }
        # down: the next MatMul
        v = outs[0]
        until (n = @uses[v].last)&.op_type == "MatMul"
          fail!("#{v}: no matmul after it") unless n && n.outputs.size == 1
          v = n.outputs[0]
        end
        d, = readers(v, 1)
        nodes = []
        e = expr(v, outs.zip(%w[a b]).to_h, nodes)
        if ms.size == 2 && e[0] == "*" && e[2] == "a" # the gate is what the function is of
          ws.reverse!
          e = expr(v, outs.zip(%w[b a]).to_h, [])
        end
        fail!("#{x}: not every matmul reaches #{what(d)}") unless XdnaMap.inputs(e).size == ms.size
        (outs + nodes.map { |k| k.outputs[0] } - [v]).each do |o|
          fail!("#{o} is an output of the graph") if @outs.include?(o)
          bad = @uses[o].find { |u| nodes.none? { |k| k.equal?(u) } } and fail!("#{what(bad)}: reads #{o}, one of its readers beside the MLP")
        end
        [d.outputs[0], { **(ms.size == 2 ? { "gate" => ws[0] } : {}), "up" => ws[-1], "down" => matmul(d, v) }, e]
      end

      # the norm that Gemma has after o and after down, before the add -> [its output, the gain's name], or y as it is
      def post_norm(y)
        n = @uses[y].first
        return [y, nil] unless n&.op_type == "SimplifiedLayerNormalization"

        readers(y, 1)
        norm(n, y)
      end

      def run
        emb = @uses["input_ids"].select { |n| n.op_type == "Gather" }
        fail!("no embedding: #{emb.size} Gather nodes read input_ids") unless emb.size == 1 && @g.inputs.any? { |i| i.name == "input_ids" }
        take(emb[0], { "axis" => [0] })
        table = floats(emb[0].inputs[0], nil, emb[0])
        @hid = table.dims[1]
        s = emb[0].outputs[0]
        times = 1.0
        if (n = @uses[s].first)&.op_type == "Mul" && n.domain.empty?
          readers(s, 1)
          times = scalar(@const[(n.inputs - [s])[0]]) or fail!("#{what(n)}: the embedding times something that is not a number")
          take(n)
          s = n.outputs[0]
        end
        first = @uses[s].find { |n| n.op_type == "SimplifiedLayerNormalization" } or fail!("#{s}: no norm after the embedding")
        x, gain = norm(first, s)
        layers = []
        shapes = []
        until (r = @uses[x]).size == 1
          y, mats, own, shape = attention(x, readers(x, 3))
          o, = readers(y, 1)
          mats["o"] = matmul(o, y)
          check_stream(s, x)
          y, post = post_norm(o.outputs[0])
          m, s2, mgain = add_norm(s, y)
          fail!("layer #{layers.size}: the stream ends before the MLP") unless s2
          d, mm, act = mlp(m)
          d, post2 = post_norm(d)
          mats.merge!(mm)
          check_stream(s2, m)
          prev = gain
          x, s, gain = add_norm(s2, d)
          layers << { mats: mats.transform_values { |w| w.slice(:name, :t) }, attn_norm: prev, mlp_norm: mgain,
                      post_attn: post, post_mlp: post2, **own }
          shapes << [mats.transform_values { |w| w.values_at(:k, :n) }, shape, act, [own[:qn], post, post2].map(&:nil?)]
          fail!("layer #{layers.size - 1} is not like layer 0") unless shapes.last == shapes[0]
          break unless s # the last norm; its matmul is the head
        end
        fail!("no layers") if layers.empty?
        # the stream ends at the last norm: fused with the add, nothing reads it
        readers(s, @by[x].op_type == "SkipSimplifiedLayerNormalization" ? 0 : 1) if s
        head, = readers(x, 1)
        w = matmul(head, x)
        y = head.outputs[0]
        until @outs.include?(y)
          c, = readers(y, 1)
          fail!("#{what(c)} after the logits") unless c.op_type == "Cast" && FLOATS.include?(c["to"])
          take(c, { "to" => nil })
          y = c.outputs[0]
        end
        fail!("#{y} is read again") unless @uses[y].empty?
        fail!("the logits' width #{w[:n]}, the embedding has #{table.dims[0]}") unless w[:n] == table.dims[0]
        # what is left (masks, positions, constants) may not read what the layers computed
        made = @seen.keys.reject { |n| n.op_type == "Transpose" }.flat_map(&:outputs).reject(&:empty?)
        rest = @g.nodes.reject { |n| @seen[n] }
        bad = rest.find { |n| n.inputs.intersect?(made) } and fail!("#{what(bad)}: not part of a layer")
        rest_out = rest.flat_map(&:outputs) & @outs
        fail!("outputs #{rest_out} are not of a layer") unless rest_out.empty?
        fail!("different epsilons #{@epss.uniq}") unless @epss.uniq.size == 1

        mats, shape, act, (_, *post) = shapes[0]
        fail!("only one of a layer's two sums has a norm of what it adds") unless post.uniq.size == 1
        { spec: spec(mats, shape, w[:n], act, !post[0], layers.size),
          model: { embed: emb[0].inputs[0], embed_scale: times, head: w.slice(:name, :t), final_norm: gain, vocab: w[:n], hid: @hid, **shape, layers: layers } }
      end

      def spec(m, a, vocab, act, post, layers)
        fail!("gate #{m["gate"]}, up #{m["up"]}") unless [nil, m["up"]].include?(m["gate"])
        XdnaChain.layers_spec(hid: @hid, q: a[:nh] * a[:hd], kv: a[:nkv] * a[:hd], inter: m["up"][1], vocab: vocab, layers: layers,
                              bits: 8, eps: @epss[0], act: act, post: post)
      end
    end
  end
end
