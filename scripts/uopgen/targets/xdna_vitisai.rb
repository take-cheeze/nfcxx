# frozen_string_literal: true
# AMD Ryzen AI / Vitis AI EP NPU target legalizer, support checker, and graph splitter in Ruby.
#
# Ports onnxsim/vitisai_target.py (materialize_conv_defaults through DequantizeLinear
# chains, check_vitisai_support for default-attr Conv / LSTM / If / bf16, and
# split_model prefix/suffix boundary cutting) with zero Python/ONNX dependency.
module UopGen
  module XdnaVitisAI
    class Error < StandardError; end

    REQUIRED_CONV_ATTRS = %w[strides pads dilations kernel_shape group].freeze

    # Resolves static weight dims behind `value_name`, following DequantizeLinear chains.
    # nodes: [{ op:, name:, inputs: [...], outputs: [...], attrs: {} }, ...]
    # initializers: { name => { dims: [...], dtype: "..." } }
    def self.resolve_weight_dims(nodes, initializers, value_name)
      producers = {}
      nodes.each do |n|
        (n[:outputs] || []).each { |o| producers[o] = n if o && !o.empty? }
      end
      name = value_name
      seen = {}
      loop do
        return nil if seen[name]
        seen[name] = true
        init = initializers[name]
        return init[:dims].dup if init && init[:dims]

        prod = producers[name]
        return nil unless prod && prod[:op] == "DequantizeLinear"

        name = prod[:inputs][0]
      end
    end

    # Materializes explicit Conv defaults required by Vitis AI EP's XIR lowering.
    # Returns { nodes: Array, messages: Array<String> } without mutating inputs.
    def self.legalize_conv_defaults(nodes, initializers)
      messages = []
      out_nodes = nodes.map do |n|
        attrs = (n[:attrs] || {}).transform_keys(&:to_s)
        if n[:op] != "Conv" || (n[:inputs] || []).size < 2
          next n.merge(attrs: attrs)
        end

        missing = REQUIRED_CONV_ATTRS.reject { |a| attrs.key?(a) }
        next n.merge(attrs: attrs) if missing.empty?

        dims = resolve_weight_dims(nodes, initializers, n[:inputs][1])
        next n.merge(attrs: attrs) if dims.nil? || dims.size < 3

        spatial = dims.size - 2
        defaults = {
          "strides" => Array.new(spatial, 1),
          "pads" => Array.new(2 * spatial, 0),
          "dilations" => Array.new(spatial, 1),
          "kernel_shape" => dims[2..],
          "group" => 1
        }
        filled = []
        new_attrs = attrs.dup
        REQUIRED_CONV_ATTRS.each do |attr|
          if missing.include?(attr)
            new_attrs[attr] = defaults[attr]
            filled << attr
          end
        end
        label = n[:name] || (n[:outputs] && n[:outputs][0]) || "<unnamed>"
        messages << "Conv node #{label.inspect}: materialized default attributes (#{filled.join(', ')})"
        n.merge(attrs: new_attrs)
      end
      { nodes: out_nodes, messages: messages }
    end

    # Advisory scan for Vitis AI EP hard-failure patterns (Ryzen AI 1.8 / Strix Halo):
    # - Conv missing any REQUIRED_CONV_ATTRS (XIR SIGABRT)
    # - LSTM nodes (session creation segfault)
    # - If nodes (MLIR lowering abort on dynamic empty-guard If)
    # - bf16-typed inputs/outputs/initializers (INVALID_GRAPH)
    def self.check_support(nodes:, inputs: [], outputs: [], initializers: {})
      messages = []
      nodes.each do |n|
        label = n[:name] || (n[:outputs] && n[:outputs][0]) || "<unnamed>"
        case n[:op]
        when "Conv"
          if (n[:inputs] || []).size >= 2
            attrs = (n[:attrs] || {}).transform_keys(&:to_s)
            if REQUIRED_CONV_ATTRS.any? { |a| !attrs.key?(a) }
              messages << "Conv node #{label.inspect} relies on default attributes (XIR stride REQUIRED); run legalize_conv_defaults first."
            end
          end
        when "LSTM"
          messages << "LSTM node #{label.inspect} segfaults Vitis AI EP session creation; keep on CPU provider."
        when "If"
          messages << "If node #{label.inspect} may abort Vitis AI EP MLIR lowering; split the model at the If boundary."
        end
      end

      (inputs + outputs).each do |vi|
        if %w[bfloat16 bf16].include?(vi[:dtype].to_s.downcase)
          messages << "Tensor #{vi[:name].inspect} is bf16-typed; Vitis AI EP rejects bf16 graphs (use fp32 + config_file)."
        end
      end
      initializers.each do |name, info|
        if %w[bfloat16 bf16].include?(info[:dtype].to_s.downcase)
          messages << "Tensor #{name.inspect} is bf16-typed; Vitis AI EP rejects bf16 graphs (use fp32 + config_file)."
        end
      end
      messages
    end

    # Splits a graph into (prefix, suffix) at `boundary` tensors (exact port of vitisai_target.split_model).
    # Side inputs crossing the cut join the boundary automatically; shared initializers are duplicated.
    def self.split_graph(nodes:, inputs:, outputs:, initializers: {}, boundary:)
      produced = {}
      producer_of = {}
      nodes.each do |n|
        (n[:outputs] || []).each do |o|
          next if o.nil? || o.empty?

          produced[o] = true
          producer_of[o] = n
        end
      end

      unknown = boundary.reject { |t| produced[t] }
      raise Error, "boundary tensors not produced by the graph: #{unknown.inspect}" unless unknown.empty?

      upstream = {}
      queue = boundary.dup
      boundary.each { |t| upstream[t] = true }
      until queue.empty?
        node = producer_of[queue.pop]
        next unless node

        (node[:inputs] || []).each do |inp|
          if inp && !inp.empty? && produced[inp] && !upstream[inp]
            upstream[inp] = true
            queue << inp
          end
        end
      end

      prefix_nodes = []
      suffix_nodes = []
      nodes.each do |n|
        if (n[:outputs] || []).any? { |o| upstream[o] }
          prefix_nodes << n
        else
          suffix_nodes << n
        end
      end

      produced_prefix = {}
      prefix_nodes.each { |n| (n[:outputs] || []).each { |o| produced_prefix[o] = true if o && !o.empty? } }
      produced_suffix = {}
      suffix_nodes.each { |n| (n[:outputs] || []).each { |o| produced_suffix[o] = true if o && !o.empty? } }

      side_cut = []
      suffix_nodes.each do |n|
        (n[:inputs] || []).each do |i|
          side_cut << i if i && !i.empty? && produced_prefix[i] && !boundary.include?(i)
        end
      end
      cut = boundary.dup + side_cut.uniq.sort

      needed_inits = lambda do |ns|
        res = {}
        ns.each do |n|
          (n[:inputs] || []).each { |i| res[i] = initializers[i] if initializers.key?(i) }
        end
        res
      end

      external = []
      suffix_nodes.each do |n|
        (n[:inputs] || []).each do |i|
          if i && !i.empty? && !produced_prefix[i] && !produced_suffix[i] && !initializers.key?(i)
            external << i
          end
        end
      end

      prefix = {
        nodes: prefix_nodes,
        inputs: inputs,
        outputs: cut,
        initializers: needed_inits.call(prefix_nodes)
      }
      suffix = {
        nodes: suffix_nodes,
        inputs: cut + external.uniq.sort,
        outputs: outputs,
        initializers: needed_inits.call(suffix_nodes)
      }
      [prefix, suffix]
    end
  end
end
