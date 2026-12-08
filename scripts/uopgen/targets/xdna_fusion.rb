# frozen_string_literal: true

# AMD XDNA2 (AIE2P / Strix Halo) QDQ ResNet Fusion Planner, Connected Graph-Region
# & Tensor-Lifetime Planner, and AIE2P Layer-Engine C++ Descriptor/Kernel Emitter.
#
# Ported from onnx-simplifier `scripts/xdna/resnet_plan.py`, `scripts/xdna/graph_fusion.py`,
# and `scripts/xdna/kernels/layer_engine.cc` into pure Ruby (CRuby 3.x stdlib only).

module UopGen
  module XdnaFusion
    QDQ_OPS = %w[QuantizeLinear DequantizeLinear].freeze
    STATIC_OPS = %w[Constant].freeze
    BODY_OPS = %w[
      Conv Gemm Relu Add Mul MaxPool AveragePool GlobalAveragePool
      Flatten Reshape Transpose Concat
    ].freeze
    FUSIBLE_PRODUCERS = %w[Conv Gemm].freeze
    FUSIBLE_POST_OPS = %w[Relu].freeze

    ResNetFusion = Struct.new(:node_indices, :op_types, :kernel_kind, keyword_init: true)

    ResNetPlan = Struct.new(
      :total_nodes,
      :op_counts,
      :semantic_nodes,
      :boundary_qdq_nodes,
      :internal_qdq_nodes,
      :fusions,
      :unsupported_ops,
      :estimated_dispatches,
      keyword_init: true
    ) do
      def fusion_reduction_percent
        return 0.0 if semantic_nodes == 0

        100.0 * (semantic_nodes - estimated_dispatches) / semantic_nodes
      end

      def to_h
        {
          total_nodes: total_nodes,
          op_counts: op_counts,
          semantic_nodes: semantic_nodes,
          boundary_qdq_nodes: boundary_qdq_nodes,
          internal_qdq_nodes: internal_qdq_nodes,
          unsupported_ops: unsupported_ops,
          estimated_dispatches: estimated_dispatches,
          fusion_reduction_percent: fusion_reduction_percent,
          fusions: fusions.map do |g|
            { node_indices: g.node_indices, op_types: g.op_types, kernel_kind: g.kernel_kind }
          end
        }
      end
    end

    GraphRegion = Struct.new(
      :region_id,
      :node_indices,
      :op_types,
      :input_values,
      :constant_values,
      :output_values,
      :internal_qdq_nodes,
      :instructions,
      :internal_tensors,
      :peak_live_bytes,
      :device_lowering_gaps,
      keyword_init: true
    ) do
      def to_h
        {
          region_id: region_id,
          status: "planning_only_not_executable",
          node_indices: node_indices,
          op_types: op_types,
          input_values: input_values,
          constant_values: constant_values,
          output_values: output_values,
          internal_qdq_nodes: internal_qdq_nodes,
          instructions: instructions,
          internal_tensors: internal_tensors,
          peak_live_bytes_known: peak_live_bytes,
          device_lowering_gaps: device_lowering_gaps
        }
      end
    end

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    def build_consumers(nodes)
      consumers = Hash.new { |h, k| h[k] = [] }
      nodes.each_with_index do |node, idx|
        (node[:inputs] || []).each_with_index do |val, inp_idx|
          consumers[val] << [idx, inp_idx] if val && !val.empty?
        end
      end
      consumers
    end

    def next_semantic(node_index, nodes, consumers)
      frontier = (nodes[node_index][:outputs] || []).dup
      seen = {}
      result = []
      until frontier.empty?
        val = frontier.pop
        next if seen[val]

        seen[val] = true
        (consumers[val] || []).each do |c_idx, _inp_idx|
          consumer = nodes[c_idx]
          if QDQ_OPS.include?(consumer[:op_type])
            frontier.concat(consumer[:outputs] || [])
          else
            result << c_idx unless result.include?(c_idx)
          end
        end
      end
      result
    end

    # --- 1. Static QDQ ResNet Fusion Planner ---

    def plan_qdq_resnet(graph)
      nodes = graph[:nodes] || []
      consumers = build_consumers(nodes)
      graph_inputs = (graph[:inputs] || []).each_with_object({}) { |v, h| h[v] = true }
      graph_outputs = (graph[:outputs] || []).each_with_object({}) { |v, h| h[v] = true }

      counts = Hash.new(0)
      nodes.each { |n| counts[n[:op_type]] += 1 }

      semantic = nodes.each_index.reject do |i|
        op = nodes[i][:op_type]
        QDQ_OPS.include?(op) || STATIC_OPS.include?(op)
      end

      boundary = {}
      nodes.each_with_index do |node, idx|
        op = node[:op_type]
        if op == "QuantizeLinear" && (node[:inputs] || []).any? { |v| graph_inputs[v] }
          boundary[idx] = true
        end
        if op == "DequantizeLinear" && (node[:outputs] || []).any? { |v| graph_outputs[v] }
          boundary[idx] = true
        end
      end

      unsupported = semantic.map { |i| nodes[i][:op_type] }.reject { |op| BODY_OPS.include?(op) }.uniq.sort

      fusions = []
      consumed = {}
      semantic.each do |idx|
        next if consumed[idx]

        op = nodes[idx][:op_type]
        following = next_semantic(idx, nodes, consumers)
        if FUSIBLE_PRODUCERS.include?(op) && following.length == 1
          post_idx = following[0]
          post_op = nodes[post_idx][:op_type]
          if FUSIBLE_POST_OPS.include?(post_op)
            kind = op == "Conv" ? "conv_relu_int8" : "gemm_relu_int8"
            fusions << ResNetFusion.new(
              node_indices: [idx, post_idx],
              op_types: [op, post_op],
              kernel_kind: kind
            )
            consumed[idx] = true
            consumed[post_idx] = true
            next
          end
        end

        kind = {
          "Conv" => "conv_int8",
          "Gemm" => "gemm_int8",
          "Add"  => "residual_add_int8",
          "Relu" => "relu_int8"
        }.fetch(op, op.downcase)
        fusions << ResNetFusion.new(node_indices: [idx], op_types: [op], kernel_kind: kind)
        consumed[idx] = true
      end

      qdq_total = QDQ_OPS.sum { |op| counts[op] }
      ResNetPlan.new(
        total_nodes: nodes.length,
        op_counts: counts,
        semantic_nodes: semantic.length,
        boundary_qdq_nodes: boundary.keys.sort,
        internal_qdq_nodes: qdq_total - boundary.length,
        fusions: fusions,
        unsupported_ops: unsupported,
        estimated_dispatches: fusions.length
      )
    end

    # --- 2. Connected Graph-Region & Tensor-Lifetime Planner ---

    def semantic_edges(nodes, consumers)
      producer = {}
      nodes.each_with_index do |node, idx|
        (node[:outputs] || []).each { |o| producer[o] = idx if o && !o.empty? }
      end

      edges = []
      seen_edges = {}
      nodes.each_with_index do |node, source|
        op = node[:op_type]
        next if QDQ_OPS.include?(op) || STATIC_OPS.include?(op)

        (node[:outputs] || []).each do |out_val|
          next if out_val.nil? || out_val.empty?

          queue = [[out_val, []]]
          visited = {}
          until queue.empty?
            val, qdq_path = queue.shift
            next if visited[val]

            visited[val] = true
            (consumers[val] || []).each do |target, _inp_idx|
              t_op = nodes[target][:op_type]
              if QDQ_OPS.include?(t_op)
                t_out = (nodes[target][:outputs] || [])[0]
                queue << [t_out, qdq_path + [target]] if t_out
              elsif target != source
                edge = [source, target, out_val, qdq_path]
                unless seen_edges[edge]
                  seen_edges[edge] = true
                  edges << edge
                end
              end
            end
          end
        end
      end
      [producer, edges]
    end

    def qdq_root(val, producer, nodes)
      seen = {}
      cur = val
      while cur && !cur.empty? && !seen[cur]
        seen[cur] = true
        idx = producer[cur]
        return cur if idx.nil? || !QDQ_OPS.include?(nodes[idx][:op_type])

        cur = (nodes[idx][:inputs] || [])[0]
      end
      cur
    end

    def qdq_path_to_root(val, producer, nodes)
      path = []
      seen = {}
      cur = val
      while cur && !cur.empty? && !seen[cur]
        seen[cur] = true
        idx = producer[cur]
        break if idx.nil? || !QDQ_OPS.include?(nodes[idx][:op_type])

        path << idx
        cur = (nodes[idx][:inputs] || [])[0]
      end
      path
    end

    def infer_value_metadata(graph)
      nodes = graph[:nodes] || []
      shapes = {}
      sizes = {}

      (graph[:shapes] || {}).each do |k, v|
        next unless v.is_a?(Array) && !v.empty?

        spec = v.each_with_index.map { |d, ax| (ax == 0 && d.to_i == 0) ? 1 : d.to_i }
        shapes[k] = spec if spec.all? { |d| d >= 0 }
      end
      (graph[:elem_bytes] || {}).each { |k, b| sizes[k] = b.to_i }
      (graph[:initializers] || {}).each do |k, v|
        if v.is_a?(Hash)
          shapes[k] = v[:shape].map(&:to_i) if v[:shape]
          sizes[k] = v[:elem_bytes].to_i if v[:elem_bytes]
        elsif v.is_a?(Array)
          shapes[k] = v.map(&:to_i)
        end
      end

      const_ints = {}
      (graph[:constant_ints] || {}).each { |k, v| const_ints[k] = v.map(&:to_i) }
      nodes.each do |node|
        next unless node[:op_type] == "Constant" && node[:outputs] && !node[:outputs].empty?

        raw = attr_get(node[:attrs], :value)
        const_ints[node[:outputs][0]] = raw.map(&:to_i) if raw.is_a?(Array)
      end

      nodes.each do |node|
        op = node[:op_type]
        if op == "QuantizeLinear" && node[:outputs] && !node[:outputs].empty?
          sizes[node[:outputs][0]] ||= 1
        elsif QDQ_OPS.include?(op) || BODY_OPS.include?(op)
          (node[:outputs] || []).each { |o| sizes[o] ||= 4 }
        end
      end

      (nodes.length + 1).times do
        changed = false
        nodes.each do |node|
          inps = node[:inputs] || []
          outs = node[:outputs] || []
          next if inps.empty? || outs.empty?

          op = node[:op_type]
          src = shapes[inps[0]]
          attrs = node[:attrs] || {}
          inferred = nil

          if QDQ_OPS.include?(op) || %w[Relu Add Mul].include?(op)
            inferred = src
          elsif op == "Conv" && src && src.length == 4 && inps.length >= 2 && shapes[inps[1]]&.length == 4
            wsh = shapes[inps[1]]
            st = attr_get(attrs, :strides, [1, 1])
            dil = attr_get(attrs, :dilations, [1, 1])
            pads = attr_get(attrs, :pads, [0, 0, 0, 0])
            oh = (src[2] + pads[0] + pads[2] - dil[0] * (wsh[2] - 1) - 1) / st[0] + 1
            ow = (src[3] + pads[1] + pads[3] - dil[1] * (wsh[3] - 1) - 1) / st[1] + 1
            inferred = [src[0], wsh[0], oh, ow]
          elsif %w[MaxPool AveragePool].include?(op) && src && src.length == 4
            ks = attr_get(attrs, :kernel_shape)
            if ks && ks.length == 2
              st = attr_get(attrs, :strides, [1, 1])
              pads = attr_get(attrs, :pads, [0, 0, 0, 0])
              oh = (src[2] + pads[0] + pads[2] - ks[0]) / st[0] + 1
              ow = (src[3] + pads[1] + pads[3] - ks[1]) / st[1] + 1
              inferred = [src[0], src[1], oh, ow]
            end
          elsif op == "GlobalAveragePool" && src && src.length >= 3
            inferred = src[0, 2] + Array.new(src.length - 2, 1)
          elsif op == "Flatten" && src
            axis = attr_get(attrs, :axis, 1).to_i
            inferred = [src[0...axis].reduce(1, :*), src[axis..].reduce(1, :*)]
          elsif op == "Reshape" && src && inps.length > 1 && const_ints[inps[1]]
            target = const_ints[inps[1]]
            allowzero = attr_get(attrs, :allowzero, 0).to_i != 0
            resolved = target.each_with_index.map do |d, ax|
              (d == 0 && !allowzero && ax < src.length) ? src[ax] : d
            end
            unknown = resolved.each_index.select { |i| resolved[i] == -1 }
            if unknown.length <= 1 && resolved.all? { |d| d > 0 || d == -1 }
              total = src.reduce(1, :*)
              known = resolved.reject { |d| d == -1 }.reduce(1, :*)
              if unknown.length == 1 && known > 0 && (total % known == 0)
                resolved[unknown[0]] = total / known
              end
              inferred = resolved if resolved.all? { |d| d > 0 } && resolved.reduce(1, :*) == total
            end
          elsif op == "Transpose" && src
            perm = attr_get(attrs, :perm) || (0...src.length).to_a.reverse
            inferred = perm.map { |ax| src[ax] } if perm.sort == (0...src.length).to_a
          elsif op == "Concat" && !inps.empty?
            ishs = inps.map { |i| shapes[i] }
            if ishs.all?
              rank = ishs[0].length
              axis = attr_get(attrs, :axis, 0).to_i
              axis += rank if axis < 0
              if axis >= 0 && axis < rank && ishs.all? { |s| s.length == rank }
                compat = ishs[1..].all? do |s|
                  (0...rank).all? { |d| d == axis || s[d] == ishs[0][d] }
                end
                if compat
                  dims = ishs[0].dup
                  dims[axis] = ishs.sum { |s| s[axis] }
                  inferred = dims
                end
              end
            end
          elsif op == "Gemm" && inps.length >= 2
            lsh = shapes[inps[0]]
            rsh = shapes[inps[1]]
            if lsh && rsh && lsh.length == 2 && rsh.length == 2
              ta = attr_get(attrs, :transA, 0).to_i != 0
              tb = attr_get(attrs, :transB, 0).to_i != 0
              inferred = [ta ? lsh[1] : lsh[0], tb ? rsh[0] : rsh[1]]
            end
          end

          if inferred
            outs.each do |o|
              unless shapes.key?(o)
                shapes[o] = inferred
                changed = true
              end
            end
          end
        end
        break unless changed
      end

      [shapes, sizes]
    end

    def plan_graph_regions(graph)
      nodes = graph[:nodes] || []
      consumers = build_consumers(nodes)
      producer, edges = semantic_edges(nodes, consumers)

      semantic = nodes.each_index.reject do |i|
        op = nodes[i][:op_type]
        QDQ_OPS.include?(op) || STATIC_OPS.include?(op)
      end
      candidates = semantic.select { |i| BODY_OPS.include?(nodes[i][:op_type]) }
      cand_set = candidates.each_with_object({}) { |i, h| h[i] = true }

      adj = candidates.each_with_object({}) { |i, h| h[i] = {} }
      edges.each do |src, dst, _val, _qpath|
        if cand_set[src] && cand_set[dst]
          adj[src][dst] = true
          adj[dst][src] = true
        end
      end

      components = []
      unseen = candidates.dup
      until unseen.empty?
        first = unseen.min
        stack = [first]
        comp = {}
        until stack.empty?
          cur = stack.pop
          next if comp[cur]

          comp[cur] = true
          unseen.delete(cur)
          adj[cur].each_key { |nbr| stack << nbr unless comp[nbr] }
        end
        components << comp.keys.sort
      end
      components.sort_by!(&:first)

      graph_inputs = (graph[:inputs] || []).each_with_object({}) { |v, h| h[v] = true }
      graph_outputs = (graph[:outputs] || []).each_with_object({}) { |v, h| h[v] = true }
      init_names = (graph[:initializers] || {}).keys.each_with_object({}) { |v, h| h[v] = true }
      const_outputs = {}
      nodes.each do |n|
        next unless n[:op_type] == "Constant"

        (n[:outputs] || []).each { |o| const_outputs[o] = true }
      end

      shapes, sizes = infer_value_metadata(graph)
      regions = []

      components.each_with_index do |group, region_id|
        members = group.each_with_object({}) { |i, h| h[i] = true }
        qdq_nodes = {}
        input_values = {}
        constant_values = {}
        output_values = {}
        internal_tensors = []

        edges.each do |src, dst, out_val, qpath|
          if members[src] && members[dst]
            qpath.each { |q| qdq_nodes[q] = true }
            t_info = { value: out_val, producer: src, first_use: src, last_use: dst }
            if shapes[out_val] && sizes[out_val]
              t_info[:shape] = shapes[out_val]
              t_info[:nbytes] = shapes[out_val].reduce(1, :*) * sizes[out_val]
            end
            internal_tensors << t_info
          elsif members[src] && !members[dst]
            output_values[out_val] = true
          end
        end

        group.each do |idx|
          (nodes[idx][:outputs] || []).each do |o|
            if graph_outputs[o]
              output_values[o] = true
            else
              # Follow any Q/DQ chain to see if this output reaches a graph output
              q = [o]
              seen_o = {}
              reached_out = false
              until q.empty?
                cur_v = q.shift
                next if seen_o[cur_v]

                seen_o[cur_v] = true
                (consumers[cur_v] || []).each do |c_idx, _|
                  next unless QDQ_OPS.include?(nodes[c_idx][:op_type])

                  (nodes[c_idx][:outputs] || []).each do |co|
                    if graph_outputs[co]
                      reached_out = true
                    else
                      q << co
                    end
                  end
                end
              end
              output_values[o] = true if reached_out
            end
          end
          (nodes[idx][:inputs] || []).each do |inp|
            next if inp.nil? || inp.empty?

            qdq_path_to_root(inp, producer, nodes).each { |q| qdq_nodes[q] = true }
          end
        end

        const_node_indices = {}
        (group + qdq_nodes.keys).each do |idx|
          (nodes[idx][:inputs] || []).each do |val|
            next if val.nil? || val.empty?

            p_idx = producer[val]
            const_node_indices[p_idx] = true if p_idx && STATIC_OPS.include?(nodes[p_idx][:op_type])
          end
        end

        program_indices = (members.keys + qdq_nodes.keys + const_node_indices.keys).uniq.sort
        instructions = program_indices.map do |idx|
          n = nodes[idx]
          {
            node_index: idx,
            op_type: n[:op_type],
            inputs: (n[:inputs] || []).reject { |v| v.nil? || v.empty? },
            outputs: (n[:outputs] || []).reject { |v| v.nil? || v.empty? },
            attributes: n[:attrs] || {},
            quantization_edge: QDQ_OPS.include?(n[:op_type])
          }
        end

        program_outputs = {}
        instructions.each { |ins| ins[:outputs].each { |o| program_outputs[o] = true } }
        instructions.each do |ins|
          ins[:inputs].each do |val|
            next if program_outputs[val]

            root = qdq_root(val, producer, nodes)
            if init_names[root] || const_outputs[root]
              constant_values[root] = true
            elsif graph_inputs[root]
              input_values[root] = true
            else
              input_values[val] = true
            end
          end
        end

        # Merge tensor lifetimes and sweep for peak live bytes
        lifetimes = {}
        internal_tensors.each do |t|
          v = t[:value]
          if lifetimes.key?(v)
            lifetimes[v][:first_use] = [lifetimes[v][:first_use], t[:first_use]].min
            lifetimes[v][:last_use] = [lifetimes[v][:last_use], t[:last_use]].max
          else
            lifetimes[v] = t.dup
          end
        end

        events = []
        lifetimes.each_value do |t|
          next unless t[:nbytes]

          events << [t[:first_use], t[:nbytes]]
          events << [t[:last_use] + 1, -t[:nbytes]]
        end
        live = 0
        peak = 0
        events.sort_by { |pos, delta| [pos, delta] }.each do |_pos, delta|
          live += delta
          peak = live if live > peak
        end

        gaps = {}
        group.each do |idx|
          op = nodes[idx][:op_type]
          case op
          when "Conv"
            gaps["device_resident_conv_outputs"] = true
            gaps["fused_conv_epilogue"] = true
          when "Gemm"
            gaps["device_resident_gemm_outputs"] = true
          else
            gaps["device_lowering:#{op}"] = true
          end
        end

        regions << GraphRegion.new(
          region_id: region_id,
          node_indices: group,
          op_types: group.map { |i| nodes[i][:op_type] },
          input_values: input_values.keys.sort,
          constant_values: constant_values.keys.sort,
          output_values: output_values.keys.sort,
          internal_qdq_nodes: qdq_nodes.keys.sort,
          instructions: instructions,
          internal_tensors: lifetimes.values,
          peak_live_bytes: events.empty? ? nil : peak,
          device_lowering_gaps: gaps.keys.sort
        )
      end

      regions
    end

    # --- 3. AIE2P Layer-Engine Descriptor Header & Kernel Skeleton Emitter ---

    # Emit a portable C++17 header defining the 192-byte descriptor ABI shared between
    # host weight packers (`UopGen::XdnaLayerEngine`) and the AIE2P core kernel
    # (`kernels/layer_engine.cc`). Compiles cleanly on both host C++17 and AIE2P compilers.
    def emit_descriptor_header(
      region_bytes: 512,
      acc_tiles: 8,
      act_bytes: 16_384,
      scratch_blocks: 4,
      ns: "xdna_engine"
    )
      <<~CPP
        // Generated by UopGen::XdnaFusion — XDNA2 (AIE2P) Layer-Sequential Engine Descriptor ABI
        #pragma once
        #include <stdint.h>

        #ifndef ENG_REGION_BYTES
        #define ENG_REGION_BYTES #{region_bytes}
        #endif
        #ifndef ENG_ACC_TILES
        #define ENG_ACC_TILES #{acc_tiles}
        #endif
        #ifndef ENG_ACT_BYTES
        #define ENG_ACT_BYTES #{act_bytes}
        #endif
        #ifndef ENG_SCRATCH_BLOCKS
        #define ENG_SCRATCH_BLOCKS #{scratch_blocks}
        #endif

        namespace #{ns} {

        constexpr int DESC_BYTES = 192;
        constexpr int DESC_WORDS = DESC_BYTES / 4;
        constexpr int TILE = 8;
        constexpr int CORES = 32;

        enum DescWord : int {
          D_NBP = 0,
          D_NCP,
          D_W,
          D_H,
          D_OW,
          D_OH,
          D_S,
          D_MODE,
          D_NTAPS,
          D_TAP0,
          D_NB = D_TAP0 + 9,
          D_TT0,
          D_TTN,
          D_FIRST,
          D_LAST,
          D_SHIFT,
          D_RELU,
          D_IN_FLIP,
          D_OUT_FLIP,
          D_RES,
          D_EA,
          D_EB,
          D_BIAS,
          D_CORE,
          D_TI0,
          D_CP0,
          D_REG,
          D_CLAMP,
          D_KSZ,
        };

        enum EngineMode : int {
          MODE_CONV_DIRECT = 0,
          MODE_CONV_GATHER = 1,
          MODE_DW = 4,
          MODE_LUT = 5,
          MODE_COPY = 6,
          MODE_UP = 7,
          MODE_MAXPOOL = 8,
          MODE_ADD = 9,
          MODE_GAP = 10,
          MODE_BMUL = 11,
          MODE_AVGPOOL = 12,
          MODE_D2S = 13,
          MODE_CGATHER = 14,
          MODE_AMM = 15,
        };

        constexpr int pos(int v) { return v > 0 ? v : 0; }

        struct LayerDesc {
          const int32_t *d;
          const int8_t *weights;
          const int32_t *bias;
          int nbp, ncp, w, h, ow, oh, s, mode, ntaps, nb;
          int tt0, ttn, first, last, shift, relu, in_flip, out_flip;
          int res, ea, eb, core, ti0, cp0, clamp, reg, ksz;
          int op, t_out;
          int taps[9];
        };

        inline LayerDesc load_layer_desc(const uint8_t *slot) {
          LayerDesc l{};
          l.d = reinterpret_cast<const int32_t *>(slot);
          const int32_t *d = l.d;
          l.weights = reinterpret_cast<const int8_t *>(slot + DESC_BYTES);
          l.nbp = d[D_NBP]; l.ncp = d[D_NCP]; l.w = d[D_W]; l.h = d[D_H];
          l.ow = d[D_OW]; l.oh = d[D_OH]; l.s = d[D_S]; l.mode = d[D_MODE];
          l.ntaps = d[D_NTAPS];
          for (int i = 0; i < 9; ++i) l.taps[i] = d[D_TAP0 + i];
          l.nb = d[D_NB]; l.tt0 = d[D_TT0]; l.ttn = d[D_TTN];
          l.first = d[D_FIRST]; l.last = d[D_LAST];
          l.shift = pos(d[D_SHIFT]); l.relu = d[D_RELU];
          l.in_flip = d[D_IN_FLIP]; l.out_flip = d[D_OUT_FLIP];
          l.res = d[D_RES]; l.ea = d[D_EA]; l.eb = d[D_EB];
          l.core = d[D_CORE]; l.ti0 = d[D_TI0]; l.cp0 = d[D_CP0];
          l.clamp = d[D_CLAMP]; l.reg = d[D_REG]; l.ksz = d[D_KSZ];
          l.bias = reinterpret_cast<const int32_t *>(slot + DESC_BYTES + d[D_BIAS]);
          l.op = l.ow * l.oh;
          l.t_out = (l.op + 7) / 8;
          return l;
        }

        inline int64_t rse_shift(int64_t v, int s) {
          if (s <= 0) return v;
          uint64_t mag = v < 0 ? static_cast<uint64_t>(-v) : static_cast<uint64_t>(v);
          uint64_t half = uint64_t(1) << (s - 1);
          uint64_t mask = (uint64_t(1) << s) - 1;
          uint64_t rem = mag & mask;
          uint64_t q = mag >> s;
          if (rem > half || (rem == half && (q & 1u))) ++q;
          return v < 0 ? -static_cast<int64_t>(q) : static_cast<int64_t>(q);
        }

        }  // namespace #{ns}
      CPP
    end

    # Emit an AIE2P (`<aie_api/aie.hpp>`) core kernel skeleton matching `kernels/layer_engine.cc`.
    def emit_aie2p_kernel_stub(symbol: "layer_engine_step", header: "layer_engine_desc.hpp", ns: "xdna_engine")
      <<~CPP
        // Generated by UopGen::XdnaFusion — AIE2P Layer-Sequential Core Kernel Stub
        #include <aie_api/aie.hpp>
        #include "#{header}"

        namespace {
        using namespace #{ns};
        using MMUL = aie::mmul<8, 8, 8, int8, int8>;
        using v64 = aie::vector<int8, 64>;

        alignas(64) static int8_t scratch_tiles[ENG_SCRATCH_BLOCKS * 64];
        alignas(64) static int32_t acc_buf[ENG_ACC_TILES * 64];

        inline aie::vector<int32, 64> bias_tile(const int32_t *b) {
          aie::vector<int32, 8> v = aie::load_unaligned_v<8>(b);
          aie::vector<int32, 16> v2 = aie::concat(v, v);
          aie::vector<int32, 32> v4 = aie::concat(v2, v2);
          return aie::concat(v4, v4);
        }
        }  // namespace

        extern "C" void #{symbol}(
            const uint8_t *__restrict act_in,
            const uint8_t *__restrict w_slot,
            const uint8_t *__restrict res_in,
            uint8_t *__restrict act_out) {
          const #{ns}::LayerDesc L = #{ns}::load_layer_desc(w_slot);
          if (L.nb == 0) return;
          (void)act_in;
          (void)res_in;
          (void)act_out;
          (void)scratch_tiles;
          (void)acc_buf;
          (void)bias_tile;
        }
      CPP
    end
  end
end
