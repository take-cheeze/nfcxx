# frozen_string_literal: true

# WebGPU Custom Kernel Metadata, Single-Node Graph Splicer, Tuning Candidates,
# and Tinygrad UOp-to-ONNX Safe JSON Codec.
#
# Ported from onnx-simplifier `onnxsim/webgpu_kernel_metadata.py`,
# `onnxsim/webgpu_custom_kernel_runtime.py`, `onnxsim/webgpu_kernel_tuning.py`,
# and `onnxsim/tinygrad_uop_export.py` into pure Ruby (CRuby 3.x stdlib only).

require "json"

module UopGen
  module WebgpuCodegen
    KERNEL_METADATA_KEY = "onnxsim.webgpu_kernel"
    VALID_ACCESS = %w[read read_write uniform].freeze
    UOP_DOMAIN = "tinygrad.uop"
    UOP_OPSET_VERSION = 1

    module_function

    def encode_float(v)
      f = v.to_f
      return "NaN" if f.nan?
      return f > 0 ? "Infinity" : "-Infinity" if f.infinite?

      f
    end

    def decode_float(v)
      return Float::NAN if v == "NaN"
      return Float::INFINITY if v == "Infinity"
      return -Float::INFINITY if v == "-Infinity"

      v.to_f
    end

    # --- 1. WebGPU Kernel Metadata Schema (from webgpu_kernel_metadata.py) ---

    Binding = Struct.new(:group, :binding, :access, :tensor, :intermediate, :constant, keyword_init: true) do
      def self.for_tensor(tensor, group:, binding:, access: "read")
        new(group: group, binding: binding, access: access, tensor: tensor)
      end

      def self.for_intermediate(intermediate, group:, binding:, access: "read_write")
        new(group: group, binding: binding, access: access, intermediate: intermediate)
      end

      def self.for_constant(values, group:, binding:)
        new(group: group, binding: binding, access: "uniform", constant: values.map(&:to_f))
      end

      def validate!(declared_intermediates = {})
        raise ArgumentError, "invalid access #{access.inspect}" unless VALID_ACCESS.include?(access.to_s)

        sources = [tensor, intermediate, constant].compact
        raise ArgumentError, "binding must specify exactly one of tensor/intermediate/constant" unless sources.length == 1

        if constant && access.to_s != "uniform"
          raise ArgumentError, "constant binding requires access='uniform'"
        end
        if intermediate && !declared_intermediates.key?(intermediate)
          raise ArgumentError, "undeclared intermediate #{intermediate.inspect}"
        end
      end

      def to_h
        h = { "group" => group.to_i, "binding" => binding.to_i, "access" => access.to_s }
        h["tensor"] = tensor if tensor
        h["intermediate"] = intermediate if intermediate
        h["constant"] = constant.map { |v| WebgpuCodegen.encode_float(v) } if constant
        h
      end

      def self.from_h(h)
        new(
          group: h.fetch("group").to_i,
          binding: h.fetch("binding").to_i,
          access: h.fetch("access", "read").to_s,
          tensor: h["tensor"],
          intermediate: h["intermediate"],
          constant: h["constant"] ? h["constant"].map { |v| WebgpuCodegen.decode_float(v) } : nil
        )
      end
    end

    Step = Struct.new(:wgsl, :entry_point, :dispatch, :bindings, keyword_init: true) do
      def validate!(declared_intermediates = {})
        raise ArgumentError, "wgsl must be non-empty" if wgsl.to_s.empty?
        raise ArgumentError, "entry_point must be non-empty" if entry_point.to_s.empty?
        unless dispatch.is_a?(Array) && dispatch.length == 3 && dispatch.all? { |d| d.is_a?(Integer) && d > 0 }
          raise ArgumentError, "dispatch must be [x, y, z] of positive integers"
        end

        (bindings || []).each { |b| b.validate!(declared_intermediates) }
      end

      def to_h
        {
          "wgsl" => wgsl.to_s,
          "entry_point" => entry_point.to_s,
          "dispatch" => dispatch.map(&:to_i),
          "bindings" => (bindings || []).map(&:to_h)
        }
      end

      def self.from_h(h)
        new(
          wgsl: h.fetch("wgsl"),
          entry_point: h.fetch("entry_point"),
          dispatch: h.fetch("dispatch").map(&:to_i),
          bindings: (h["bindings"] || []).map { |b| Binding.from_h(b) }
        )
      end
    end

    Spec = Struct.new(:steps, :intermediates, keyword_init: true) do
      def initialize(steps:, intermediates: {})
        super(steps: steps, intermediates: intermediates)
      end

      def validate!
        raise ArgumentError, "spec must have at least one step" if (steps || []).empty?

        (intermediates || {}).each do |k, v|
          raise ArgumentError, "intermediate #{k.inspect} byte length must be positive" unless v.is_a?(Integer) && v > 0
        end
        steps.each { |s| s.validate!(intermediates || {}) }
      end

      def to_json(*_args)
        validate!
        JSON.generate({ "steps" => steps.map(&:to_h), "intermediates" => intermediates || {} })
      end

      def self.from_json(str)
        raw = JSON.parse(str)
        ints = (raw["intermediates"] || {}).transform_values(&:to_i)
        steps = (raw["steps"] || []).map { |s| Step.from_h(s) }
        spec = new(steps: steps, intermediates: ints)
        spec.validate!
        spec
      end
    end

    def attach_webgpu_kernel!(graph, node_name, spec)
      node = (graph[:nodes] || []).find { |n| n[:name] == node_name }
      raise ArgumentError, "no node named #{node_name.inspect}" unless node

      meta = (node[:metadata_props] ||= {})
      meta[KERNEL_METADATA_KEY] = spec.to_json
      node
    end

    def read_webgpu_kernel(graph, node_name)
      node = (graph[:nodes] || []).find { |n| n[:name] == node_name }
      return nil unless node

      raw = (node[:metadata_props] || {})[KERNEL_METADATA_KEY]
      raw ? Spec.from_json(raw) : nil
    end

    def list_webgpu_kernels(graph)
      out = {}
      (graph[:nodes] || []).each do |node|
        raw = (node[:metadata_props] || {})[KERNEL_METADATA_KEY]
        out[node[:name]] = Spec.from_json(raw) if raw
      end
      out
    end

    # --- 2. Graph Splitting & Single-Node Splicing (from webgpu_custom_kernel_runtime.py) ---

    def split_model(graph, boundary)
      nodes = graph[:nodes] || []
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
      raise ArgumentError, "boundary tensors not produced by graph: #{unknown.inspect}" unless unknown.empty?

      upstream = boundary.each_with_object({}) { |t, h| h[t] = true }
      queue = boundary.dup
      until queue.empty?
        n = producer_of[queue.pop]
        next unless n

        (n[:inputs] || []).each do |inp|
          if inp && produced[inp] && !upstream[inp]
            upstream[inp] = true
            queue << inp
          end
        end
      end

      up_ids = {}
      nodes.each do |n|
        up_ids[n.object_id] = true if (n[:outputs] || []).any? { |o| upstream[o] }
      end
      prefix_nodes = nodes.select { |n| up_ids[n.object_id] }
      suffix_nodes = nodes.reject { |n| up_ids[n.object_id] }

      prod_prefix = {}
      prefix_nodes.each { |n| (n[:outputs] || []).each { |o| prod_prefix[o] = true if o && !o.empty? } }
      prod_suffix = {}
      suffix_nodes.each { |n| (n[:outputs] || []).each { |o| prod_suffix[o] = true if o && !o.empty? } }

      side = []
      suffix_nodes.each do |n|
        (n[:inputs] || []).each do |i|
          side << i if i && prod_prefix[i] && !boundary.include?(i) && !side.include?(i)
        end
      end
      cut = boundary + side.sort

      inits = graph[:initializers] || {}
      needed_inits = lambda do |sub_nodes|
        sub_inits = {}
        sub_nodes.each do |n|
          (n[:inputs] || []).each { |i| sub_inits[i] = inits[i] if inits.key?(i) }
        end
        sub_inits
      end

      external = []
      suffix_nodes.each do |n|
        (n[:inputs] || []).each do |i|
          if i && !i.empty? && !prod_prefix[i] && !prod_suffix[i] && !inits.key?(i) && !external.include?(i)
            external << i
          end
        end
      end

      prefix = {
        inputs: (graph[:inputs] || []).dup,
        outputs: cut,
        initializers: needed_inits.call(prefix_nodes),
        nodes: prefix_nodes
      }
      suffix = {
        inputs: cut + external.sort,
        outputs: (graph[:outputs] || []).dup,
        initializers: needed_inits.call(suffix_nodes),
        nodes: suffix_nodes
      }
      [prefix, suffix]
    end

    SplitAroundNode = Struct.new(:pre, :post, :node, keyword_init: true)

    def split_around_node(graph, node_name)
      nodes = graph[:nodes] || []
      target = nodes.find { |n| n[:name] == node_name }
      raise ArgumentError, "no node named #{node_name.inspect}" unless target

      produced = {}
      nodes.each { |n| (n[:outputs] || []).each { |o| produced[o] = true if o && !o.empty? } }
      pre_boundary = (target[:inputs] || []).select { |i| i && produced[i] }

      if pre_boundary.empty?
        pre = nil
        rest = graph
      else
        pre, rest = split_model(graph, pre_boundary)
      end

      _, post = split_model(rest, (target[:outputs] || []).reject { |o| o.nil? || o.empty? })
      SplitAroundNode.new(pre: pre, post: post, node: target)
    end

    # --- 3. Kernel Tuning Candidates (from webgpu_kernel_tuning.py) ---

    KernelCandidates = Struct.new(:steps, :applied_opts, :intermediates, keyword_init: true) do
      def spec_for(index)
        Spec.new(steps: [steps.fetch(index)], intermediates: intermediates || {})
      end

      def pick_fastest(timings_ms)
        raise ArgumentError, "timings length mismatch" unless timings_ms.length == steps.length

        best_idx = timings_ms.each_with_index.min_by(&:first).last
        { index: best_idx, time_ms: timings_ms[best_idx], opt: applied_opts[best_idx], spec: spec_for(best_idx) }
      end
    end

    # --- 4. Safe Whitelisted Tinygrad UOp Arg & DAG Codec (from tinygrad_uop_export.py) ---

    UOpNode = Struct.new(:op, :dtype, :srcs, :arg, keyword_init: true)

    def encode_uop_value(v)
      case v
      when nil
        { "t" => "none" }
      when true, false
        { "t" => "bool", "v" => v }
      when Integer
        { "t" => "int", "v" => v }
      when Float
        { "t" => "float", "v" => encode_float(v) }
      when String
        { "t" => "str", "v" => v }
      when Array
        { "t" => "tuple", "v" => v.map { |e| encode_uop_value(e) } }
      when Hash
        raise ArgumentError, "tagged dict must have 't' key" unless v.key?("t") || v.key?(:t)

        t = (v["t"] || v[:t]).to_s
        case t
        when "ConstFloat"
          { "t" => "ConstFloat", "v" => encode_float(v["v"] || v[:v]) }
        when "AxisType", "AddrSpace", "Ops"
          { "t" => t, "name" => (v["name"] || v[:name]).to_s }
        when "DType"
          { "t" => "DType", "name" => (v["name"] || v[:name]).to_s, "count" => (v["count"] || v[:count] || 1).to_i }
        when "KernelInfo"
          {
            "t" => "KernelInfo",
            "name" => (v["name"] || v[:name]).to_s,
            "axis_types" => (v["axis_types"] || v[:axis_types] || []).map(&:to_s),
            "dont_use_locals" => !!(v["dont_use_locals"] || v[:dont_use_locals]),
            "beam" => (v["beam"] || v[:beam] || 0).to_i
          }
        else
          raise ArgumentError, "unsupported UOp arg tag: #{t.inspect}"
        end
      else
        raise TypeError, "unsupported UOp arg type: #{v.class}"
      end
    end

    def decode_uop_value(obj)
      raise ArgumentError, "expected tagged JSON object" unless obj.is_a?(Hash) && obj.key?("t")

      case obj["t"]
      when "none"
        nil
      when "bool"
        !!obj["v"]
      when "int"
        Integer(obj["v"])
      when "float"
        decode_float(obj["v"])
      when "str"
        obj["v"].to_s
      when "tuple"
        obj["v"].map { |e| decode_uop_value(e) }
      when "ConstFloat"
        { "t" => "ConstFloat", "v" => decode_float(obj["v"]) }
      when "AxisType", "AddrSpace", "Ops"
        { "t" => obj["t"], "name" => obj["name"].to_s }
      when "DType"
        { "t" => "DType", "name" => obj["name"].to_s, "count" => obj["count"].to_i }
      when "KernelInfo"
        {
          "t" => "KernelInfo",
          "name" => obj["name"].to_s,
          "axis_types" => (obj["axis_types"] || []).map(&:to_s),
          "dont_use_locals" => !!obj["dont_use_locals"],
          "beam" => obj["beam"].to_i
        }
      else
        raise ArgumentError, "unknown UOp arg tag: #{obj['t'].inspect}"
      end
    end

    # Export a post-schedule UOp DAG (root UOpNode) to an ONNX-shaped graph Hash under domain "tinygrad.uop".
    def uop_dag_to_graph(root)
      order = []
      visited = {}
      visit = lambda do |u|
        return if visited[u.object_id]

        visited[u.object_id] = true
        (u.srcs || []).each { |s| visit.call(s) }
        order << u
      end
      visit.call(root)

      id_to_name = {}
      order.each_with_index { |u, i| id_to_name[u.object_id] = "u#{i}" }

      nodes = order.map do |u|
        out_name = id_to_name[u.object_id]
        {
          domain: UOP_DOMAIN,
          op_type: u.op.to_s,
          name: out_name,
          inputs: (u.srcs || []).map { |s| id_to_name[s.object_id] },
          outputs: [out_name],
          attrs: {
            dtype: u.dtype.to_s,
            arg_json: JSON.generate(encode_uop_value(u.arg))
          }
        }
      end
      { domain: UOP_DOMAIN, opset: UOP_OPSET_VERSION, nodes: nodes, outputs: [id_to_name[root.object_id]] }
    end

    # Reconstruct UOpNode DAG from a graph Hash exported by `uop_dag_to_graph`.
    def graph_to_uop_dag(graph)
      by_name = {}
      (graph[:nodes] || []).each do |n|
        raise ArgumentError, "expected domain #{UOP_DOMAIN}" unless n[:domain] == UOP_DOMAIN

        srcs = (n[:inputs] || []).map { |inp| by_name.fetch(inp) }
        arg = decode_uop_value(JSON.parse(n[:attrs][:arg_json]))
        u = UOpNode.new(op: n[:op_type], dtype: n[:attrs][:dtype], srcs: srcs, arg: arg)
        by_name[n[:outputs][0]] = u
      end
      by_name.fetch(graph[:outputs][0])
    end
  end
end
