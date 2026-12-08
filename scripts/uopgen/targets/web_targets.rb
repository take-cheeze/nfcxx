# frozen_string_literal: true

# WebNN & WebGPU (onnxruntime-web) Target Compatibility Checkers & EP Island Fragmentation Estimator.
#
# Ported from onnx-simplifier `onnxsim/webnn_target.py`, `onnxsim/webgpu_target.py`,
# and `onnxsim/_ep_fragmentation.py` into pure Ruby (CRuby 3.x stdlib only).

module UopGen
  module WebTargets
    MASK_INDEX_INPUT_POSITION = 3
    PAST_INPUT_POSITION = 4
    CONV_LIKE_OPS = %w[Conv ConvTranspose].freeze
    DEFAULT_DOMAINS = ["", "ai.onnx"].freeze

    IslandReport = Struct.new(:island_count, :boundary_edge_count, :flagged_node_names, keyword_init: true) do
      def to_h
        {
          island_count: island_count,
          boundary_edge_count: boundary_edge_count,
          flagged_node_names: flagged_node_names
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

    def node_label(node, idx = nil)
      return node[:name] if node[:name] && !node[:name].empty?

      outs = node[:outputs] || []
      return outs[0] if !outs.empty? && outs[0] && !outs[0].empty?

      idx.nil? ? "<unnamed>" : "<node #{idx}>"
    end

    # --- Shared EP Fragmentation Estimator (from onnxsim/_ep_fragmentation.py) ---

    def estimate_fragmentation(graph, flagged_indices)
      nodes = graph[:nodes] || []
      flagged = flagged_indices.each_with_object({}) { |i, h| h[i] = true }

      producers = Hash.new { |h, k| h[k] = [] }
      consumers = Hash.new { |h, k| h[k] = [] }
      nodes.each_with_index do |node, i|
        (node[:outputs] || []).each { |o| producers[o] << i if o && !o.empty? }
        (node[:inputs] || []).each { |inp| consumers[inp] << i if inp && !inp.empty? }
      end

      adj = Array.new(nodes.length) { {} }
      boundary_edges = 0
      (producers.keys | consumers.keys).each do |name|
        producers[name].each do |p|
          consumers[name].each do |c|
            next if p == c

            pf = flagged.key?(p)
            cf = flagged.key?(c)
            if pf != cf
              boundary_edges += 1
            elsif !pf
              adj[p][c] = true
              adj[c][p] = true
            end
          end
        end
      end

      visited = {}
      islands = 0
      nodes.length.times do |i|
        next if flagged.key?(i) || visited[i]

        islands += 1
        stack = [i]
        visited[i] = true
        until stack.empty?
          cur = stack.pop
          adj[cur].each_key do |nxt|
            next if visited[nxt]

            visited[nxt] = true
            stack << nxt
          end
        end
      end

      flagged_names = flagged.keys.sort.map { |i| node_label(nodes[i], i) }
      IslandReport.new(
        island_count: islands,
        boundary_edge_count: boundary_edges,
        flagged_node_names: flagged_names
      )
    end

    # --- WebNN Target Checker (from onnxsim/webnn_target.py) ---

    def constant_producing_names(graph)
      names = {}
      (graph[:initializers] || {}).each_key { |k| names[k] = true }
      (graph[:nodes] || []).each do |node|
        if node[:op_type] == "Constant" && node[:outputs] && !node[:outputs].empty?
          names[node[:outputs][0]] = true
        end
      end
      names
    end

    def int64_boundary_messages(graph)
      dtypes = graph[:dtypes] || {}
      msgs = []
      [["input", graph[:inputs] || []], ["output", graph[:outputs] || []]].each do |kind, names|
        names.each do |name|
          if dtypes[name].to_s.upcase == "INT64"
            msgs << "Graph #{kind} #{name.inspect} is INT64; several WebNN backends (notably Core ML) " \
                    "do not support INT64 tensors, which can fail WebNN graph construction entirely."
          end
        end
      end
      msgs
    end

    def flagged_reshape_expand_nodes(graph)
      const_names = constant_producing_names(graph)
      flagged = []
      (graph[:nodes] || []).each_with_index do |node, i|
        op = node[:op_type].to_s
        next unless %w[Reshape Expand].include?(op)

        inps = node[:inputs] || []
        next if inps.length < 2

        shape_inp = inps[1]
        if shape_inp && !shape_inp.empty? && !const_names[shape_inp]
          flagged << [
            i,
            "#{op} node #{node_label(node).inspect} has a non-constant shape input (#{shape_inp.inspect}); " \
            "onnxruntime-web WebNN requires #{op}'s shape input to be constant."
          ]
        end
      end
      flagged
    end

    def check_webnn_support(graph)
      int64_boundary_messages(graph) + flagged_reshape_expand_nodes(graph).map(&:last)
    end

    def estimate_webnn_islands(graph)
      estimate_fragmentation(graph, flagged_reshape_expand_nodes(graph).map(&:first))
    end

    # --- WebGPU Target Checker (from onnxsim/webgpu_target.py) ---

    def flagged_attention_nodes(graph)
      flagged = []
      (graph[:nodes] || []).each_with_index do |node, i|
        next unless node[:domain].to_s == "com.microsoft" && node[:op_type].to_s == "Attention"

        inps = node[:inputs] || []
        unsupported = []
        if inps.length > MASK_INDEX_INPUT_POSITION && inps[MASK_INDEX_INPUT_POSITION] && !inps[MASK_INDEX_INPUT_POSITION].empty?
          unsupported << "mask_index=#{inps[MASK_INDEX_INPUT_POSITION].inspect}"
        end
        if inps.length > PAST_INPUT_POSITION && inps[PAST_INPUT_POSITION] && !inps[PAST_INPUT_POSITION].empty?
          unsupported << "past=#{inps[PAST_INPUT_POSITION].inspect}"
        end
        next if unsupported.empty?

        flagged << [
          i,
          "Attention node #{node_label(node).inspect} has #{unsupported.join(' and ')} wired up; " \
          "onnxruntime-web WebGPU throws at runtime instead of falling back."
        ]
      end
      flagged
    end

    def conv_spatial_rank(node, initializers)
      ks = attr_get(node[:attrs], :kernel_shape)
      return ks.length if ks.is_a?(Array)

      inps = node[:inputs] || []
      if inps.length > 1 && initializers.key?(inps[1])
        entry = initializers[inps[1]]
        dims = entry.is_a?(Hash) ? entry[:shape] : entry
        return [dims.length - 2, 0].max if dims.is_a?(Array)
      end
      nil
    end

    def flagged_conv3d_nodes(graph)
      inits = graph[:initializers] || {}
      flagged = []
      (graph[:nodes] || []).each_with_index do |node, i|
        domain = (node[:domain] || "").to_s
        op = node[:op_type].to_s
        next unless DEFAULT_DOMAINS.include?(domain) && CONV_LIKE_OPS.include?(op)
        next unless conv_spatial_rank(node, inits) == 3

        flagged << [
          i,
          "#{op} node #{node_label(node).inspect} has spatial rank 3; " \
          "onnxruntime-web WebGPU documents #{op}3d as not supported."
        ]
      end
      flagged
    end

    def flagged_resize_align_corners_downsample_nodes(graph)
      inits = graph[:initializers] || {}
      flagged = []
      (graph[:nodes] || []).each_with_index do |node, i|
        domain = (node[:domain] || "").to_s
        next unless DEFAULT_DOMAINS.include?(domain) && node[:op_type].to_s == "Resize"

        ctm = attr_get(node[:attrs], :coordinate_transformation_mode, "half_pixel").to_s
        next unless ctm == "align_corners"

        inps = node[:inputs] || []
        scales_name = inps.length > 2 ? inps[2] : ""
        next if scales_name.nil? || scales_name.empty? || !inits.key?(scales_name)

        entry = inits[scales_name]
        scales = entry.is_a?(Hash) ? entry[:value] : entry
        next unless scales.is_a?(Array) && scales.any? { |s| s.to_f < 1.0 }

        flagged << [
          i,
          "Resize node #{node_label(node).inspect} uses coordinate_transformation_mode='align_corners' " \
          "with constant downsampling scales (#{scales.inspect}); unsupported on WebGPU."
        ]
      end
      flagged
    end

    def check_webgpu_attention_support(graph)
      flagged_attention_nodes(graph).map(&:last)
    end

    def check_webgpu_conv3d_support(graph)
      flagged_conv3d_nodes(graph).map(&:last)
    end

    def check_webgpu_resize_support(graph)
      flagged_resize_align_corners_downsample_nodes(graph).map(&:last)
    end

    def check_webgpu_support(graph)
      check_webgpu_attention_support(graph) +
        check_webgpu_conv3d_support(graph) +
        check_webgpu_resize_support(graph)
    end

    def estimate_webgpu_islands(graph)
      idxs = (
        flagged_attention_nodes(graph) +
        flagged_conv3d_nodes(graph) +
        flagged_resize_align_corners_downsample_nodes(graph)
      ).map(&:first).uniq
      estimate_fragmentation(graph, idxs)
    end
  end
end
