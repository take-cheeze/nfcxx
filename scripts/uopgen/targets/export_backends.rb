# frozen_string_literal: true

# CPU & Export Backends: XNNPACK C Subgraph Codegen, TensorRT 2:4 Sparsity MatMul->Gemm
# Canonicalizer, RustNN W3C WebNN, Core ML MIL, and TFLite Export Pre-Checkers.
#
# Ported from onnx-simplifier `onnxsim/{xnnpack_codegen.h,tensorrt_sparsity.py,
# rustnn_runtime.py,coreml_export.py,tflite_export.py}` into pure Ruby (CRuby 3.x stdlib only).

module UopGen
  module ExportBackends
    # --- 1. XNNPACK v1 C Subgraph Codegen (from onnxsim/xnnpack_codegen.h/.cpp) ---

    XNNPACK_SUPPORTED_OPS = %w[
      Add Sub Mul Div Relu Sigmoid Gemm MatMul Reshape Flatten Conv GlobalAveragePool
    ].freeze

    # --- 2. RustNN / W3C WebNN (82 ops from onnxsim/rustnn_runtime.py) ---

    WEBNN_SUPPORTED_OPS = %w[
      Abs Add And ArgMax ArgMin AveragePool BatchNormalization Cast Ceil Clip
      Concat Constant Conv ConvTranspose Cos Div Elu Equal Erf Exp Expand Flatten
      Floor Gather Gelu Gemm GlobalAveragePool GlobalMaxPool Greater
      GreaterOrEqual HardSigmoid HardSwish Identity InstanceNormalization
      LayerNormalization LeakyRelu Less LessOrEqual Log MatMul Max MaxPool Min
      Mul Neg Not Or PRelu Pad Pow Reciprocal ReduceL1 ReduceL2 ReduceLogSum
      ReduceLogSumExp ReduceMax ReduceMean ReduceMin ReduceProd ReduceSum
      ReduceSumSquare Relu Reshape Round Sigmoid Sign Sin Slice Softmax Softplus
      Softsign Split Sqrt Squeeze Sub Sum Tan Tanh Transpose Unsqueeze Where Xor
    ].freeze

    ONNX_TO_WEBNN_DTYPE = {
      "FLOAT"   => "float32",
      "FLOAT16" => "float16",
      "INT32"   => "int32",
      "UINT32"  => "uint32",
      "INT64"   => "int64",
      "UINT64"  => "uint64",
      "INT8"    => "int8",
      "UINT8"   => "uint8",
      "BOOL"    => "uint8"
    }.freeze

    # --- 3. Core ML MIL Export (75 ops from onnxsim/coreml_export.py) ---

    COREML_SUPPORTED_OPS = %w[
      Abs Add And AveragePool BatchNormalization Cast Clip Concat Constant
      ConstantOfShape Conv ConvTranspose Cos DepthToSpace DequantizeLinear Div
      Equal Erf Exp Expand Flatten Floor Gather GatherND Gelu Gemm
      GlobalAveragePool GlobalMaxPool Greater GreaterOrEqual GridSample Identity
      InstanceNormalization IsNaN LayerNormalization LeakyRelu Less LessOrEqual
      Log MatMul MaxPool Mul Neg NonZero Not Pad Pow QuantizeLinear Range
      ReduceMax ReduceMean ReduceMin ReduceProd ReduceSum Relu Reshape Resize
      RoiAlign Round ScatterElements Shape Sigmoid Sin Slice Softmax Split Sqrt
      Squeeze Sub Tanh Tile TopK Transpose Unsqueeze Where
    ].freeze

    COREML_DTYPE_MAP = {
      "FLOAT"   => "fp32",
      "FLOAT16" => "fp16",
      "DOUBLE"  => "fp32",
      "INT32"   => "int32",
      "INT64"   => "int32",
      "BOOL"    => "bool"
    }.freeze

    # --- 4. TFLite Export (65 ops from onnxsim/tflite_export.py) ---

    TFLITE_SUPPORTED_OPS = %w[
      Abs Add And Atan AveragePool BatchNormalization Cast Clip Concat Constant
      Conv ConvTranspose Cos Div Dropout Erf Exp Expand Flatten Gather Gelu Gemm
      GlobalAveragePool GlobalMaxPool GreaterOrEqual GridSample Identity
      LayerNormalization LeakyRelu LessOrEqual Log MatMul Max MaxPool Min Mod Mul
      Neg PRelu Pad Pow ReduceMax ReduceMean ReduceMin ReduceProd ReduceSum Relu
      Reshape Resize ScatterND Shape Sigmoid Sin Slice Softmax Softplus Split
      Sqrt Squeeze Sub Tanh Tile TopK Transpose Unsqueeze
    ].freeze

    module_function

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    # --- Support checkers for RustNN WebNN, Core ML, TFLite ---

    def find_unsupported_ops(graph, supported_list)
      ok = supported_list.each_with_object({}) { |op, h| h[op] = true }
      bad = []
      (graph[:nodes] || []).each do |n|
        dom = (n[:domain] || "").to_s
        op = n[:op_type].to_s
        unless ["", "ai.onnx"].include?(dom) && ok[op]
          label = dom.empty? ? op : "#{dom}::#{op}"
          bad << label unless bad.include?(label)
        end
      end
      bad.sort
    end

    def find_unsupported_webnn_ops(graph)
      find_unsupported_ops(graph, WEBNN_SUPPORTED_OPS)
    end

    def find_unsupported_coreml_ops(graph)
      find_unsupported_ops(graph, COREML_SUPPORTED_OPS)
    end

    def find_unsupported_tflite_ops(graph)
      find_unsupported_ops(graph, TFLITE_SUPPORTED_OPS)
    end

    def coreml_saturate_i64(val)
      return -2_147_483_648 if val < -2_147_483_648
      return 2_147_483_647 if val > 2_147_483_647

      val.to_i
    end

    # --- TensorRT 2:4 Structured Sparsity: MatMul(X, W) -> Gemm (from tensorrt_sparsity.py) ---

    def unique_name(graph, stem, reserved)
      used = reserved.dup
      (graph[:initializers] || {}).each_key { |k| used[k] = true }
      (graph[:nodes] || []).each do |n|
        used[n[:name]] = true if n[:name]
        (n[:inputs] || []).each { |x| used[x] = true }
        (n[:outputs] || []).each { |x| used[x] = true }
      end
      cand = stem
      i = 0
      while used[cand]
        i += 1
        cand = "#{stem}_#{i}"
      end
      reserved[cand] = true
      cand
    end

    # Canonicalize MatMul(X, W_const_2d_f32) -> Gemm (direct swap for 2D X,
    # Shape/Slice/Concat/Reshape flatten/unflatten scaffold for 3D+ or unknown-rank X).
    def convert_matmul_to_gemm!(graph)
      opset = (graph[:opset] || 13).to_i
      return 0 if opset < 13

      inits = (graph[:initializers] ||= {})
      shapes = graph[:shapes] || {}
      reserved = {}
      out_nodes = []
      changed = 0

      (graph[:nodes] || []).each do |node|
        inps = node[:inputs] || []
        if node[:op_type] != "MatMul" || inps.length != 2 || !inits.key?(inps[1])
          out_nodes << node
          next
        end

        w_entry = inits[inps[1]]
        w_shape = w_entry.is_a?(Hash) ? w_entry[:shape] : nil
        w_dtype = w_entry.is_a?(Hash) ? (w_entry[:dtype] || "FLOAT").to_s.upcase : "FLOAT"
        unless w_shape.is_a?(Array) && w_shape.length == 2 && %w[FLOAT FLOAT32].include?(w_dtype)
          out_nodes << node
          next
        end

        x_name, w_name = inps
        y_name = node[:outputs][0]
        k_dim, n_dim = w_shape
        x_shape = shapes[x_name]
        stem = (node[:name] && !node[:name].empty?) ? node[:name] : y_name

        if x_shape.is_a?(Array) && x_shape.length == 2
          out_nodes << {
            op_type: "Gemm",
            name: stem,
            inputs: [x_name, w_name],
            outputs: [y_name],
            attrs: { alpha: 1.0, beta: 1.0, transA: 0, transB: 0 }
          }
        else
          # General rank scaffold: flatten leading dims -> Gemm -> unflatten back to [*leading, N]
          c_flat_sh = unique_name(graph, "#{stem}_flat_shape", reserved)
          c_starts  = unique_name(graph, "#{stem}_starts", reserved)
          c_ends    = unique_name(graph, "#{stem}_ends", reserved)
          c_n_dim   = unique_name(graph, "#{stem}_n_dim", reserved)
          inits[c_flat_sh] = { shape: [2], value: [-1, k_dim], dtype: "INT64" }
          inits[c_starts]  = { shape: [1], value: [0], dtype: "INT64" }
          inits[c_ends]    = { shape: [1], value: [-1], dtype: "INT64" }
          inits[c_n_dim]   = { shape: [1], value: [n_dim], dtype: "INT64" }

          t_x_sh    = unique_name(graph, "#{stem}_x_shape", reserved)
          t_lead    = unique_name(graph, "#{stem}_lead_dims", reserved)
          t_out_sh  = unique_name(graph, "#{stem}_out_shape", reserved)
          t_x2d     = unique_name(graph, "#{stem}_x2d", reserved)
          t_y2d     = unique_name(graph, "#{stem}_y2d", reserved)

          out_nodes.concat([
            { op_type: "Shape", name: unique_name(graph, "#{stem}_shape", reserved), inputs: [x_name], outputs: [t_x_sh], attrs: {} },
            { op_type: "Slice", name: unique_name(graph, "#{stem}_slice", reserved), inputs: [t_x_sh, c_starts, c_ends], outputs: [t_lead], attrs: {} },
            { op_type: "Concat", name: unique_name(graph, "#{stem}_concat", reserved), inputs: [t_lead, c_n_dim], outputs: [t_out_sh], attrs: { axis: 0 } },
            { op_type: "Reshape", name: unique_name(graph, "#{stem}_flatten", reserved), inputs: [x_name, c_flat_sh], outputs: [t_x2d], attrs: {} },
            { op_type: "Gemm", name: unique_name(graph, "#{stem}_gemm", reserved), inputs: [t_x2d, w_name], outputs: [t_y2d], attrs: { alpha: 1.0, beta: 1.0, transA: 0, transB: 0 } },
            { op_type: "Reshape", name: unique_name(graph, "#{stem}_unflatten", reserved), inputs: [t_y2d, t_out_sh], outputs: [y_name], attrs: {} }
          ])
        end
        changed += 1
      end

      graph[:nodes] = out_nodes if changed > 0
      changed
    end

    # --- XNNPACK Standalone C Subgraph Source Generator (from onnxsim/xnnpack_codegen.h/.cpp) ---

    def nchw_to_nhwc_dims(dims)
      dims.length == 4 ? [dims[0], dims[2], dims[3], dims[1]] : dims
    end

    def generate_xnnpack_c(graph, function_prefix: "model")
      unless function_prefix =~ /\A[A-Za-z_][A-Za-z0-9_]*\z/
        raise ArgumentError, "invalid C identifier prefix: #{function_prefix.inspect}"
      end

      nodes = graph[:nodes] || []
      shapes = graph[:shapes] || {}
      dtypes = graph[:dtypes] || {}
      inits = graph[:initializers] || {}
      inputs = graph[:inputs] || []
      outputs = graph[:outputs] || []

      nodes.each do |n|
        op = n[:op_type].to_s
        unless XNNPACK_SUPPORTED_OPS.include?(op)
          raise ArgumentError, "XNNPACK codegen v1 unsupported op: #{op}"
        end
      end

      dtypes.each do |t, dt|
        unless %w[FLOAT FLOAT32].include?(dt.to_s.upcase)
          raise ArgumentError, "XNNPACK codegen v1 supports fp32 only; #{t.inspect} is #{dt}"
        end
      end

      # Assign tensor value IDs
      tensors = []
      tid = {}
      add_tensor = lambda do |name|
        return tid[name] if tid.key?(name)

        sh = shapes[name] || (inits[name].is_a?(Hash) ? inits[name][:shape] : nil)
        if !sh.is_a?(Array) || sh.empty? || sh.any? { |d| d.nil? || d.is_a?(String) || d.to_i <= 0 }
          raise ArgumentError, "XNNPACK codegen requires static positive shape for #{name.inspect}"
        end

        id = tensors.length
        tid[name] = id
        tensors << { name: name, id: id, shape: sh.map(&:to_i), nhwc: nchw_to_nhwc_dims(sh.map(&:to_i)) }
        id
      end

      inputs.each { |i| add_tensor.call(i) }
      nodes.each do |n|
        (n[:inputs] || []).each { |i| add_tensor.call(i) if i && !i.empty? }
        (n[:outputs] || []).each { |o| add_tensor.call(o) if o && !o.empty? }
      end
      outputs.each { |o| add_tensor.call(o) }

      lines = []
      lines << "/* Generated by UopGen::ExportBackends (XNNPACK Subgraph C Codegen) */"
      lines << "#include <stddef.h>"
      lines << "#include <stdint.h>"
      lines << "#include <xnnpack.h>"
      lines << ""
      lines << "typedef struct {"
      lines << "  xnn_subgraph_t subgraph;"
      lines << "  xnn_runtime_t runtime;"
      lines << "} #{function_prefix}_model_t;"
      lines << ""
      lines << "enum xnn_status #{function_prefix}_create(#{function_prefix}_model_t *m) {"
      lines << "  enum xnn_status status = xnn_create_subgraph(#{tensors.length}, 0, &m->subgraph);"
      lines << "  if (status != xnn_status_success) return status;"
      lines << "  uint32_t ids[#{tensors.length}];"

      tensors.each do |t|
        flags = []
        flags << "XNN_VALUE_FLAG_EXTERNAL_INPUT" if inputs.include?(t[:name])
        flags << "XNN_VALUE_FLAG_EXTERNAL_OUTPUT" if outputs.include?(t[:name])
        flag_expr = flags.empty? ? "0" : flags.join(" | ")
        dims_c = t[:nhwc].join(", ")
        lines << "  {"
        lines << "    const size_t dims[] = { #{dims_c} };"
        lines << "    status = xnn_define_tensor_value(m->subgraph, xnn_datatype_fp32, #{t[:nhwc].length}, dims, NULL, #{t[:id]}, #{flag_expr}, &ids[#{t[:id]}]);"
        lines << "    if (status != xnn_status_success) return status;"
        lines << "  }"
      end

      nodes.each do |n|
        op = n[:op_type].to_s
        inps = n[:inputs] || []
        outs = n[:outputs] || []
        attrs = n[:attrs] || {}
        case op
        when "Add"
          lines << "  status = xnn_define_add2(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], ids[#{tid[outs[0]]}], 0);"
        when "Sub"
          lines << "  status = xnn_define_subtract2(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], ids[#{tid[outs[0]]}], 0);"
        when "Mul"
          lines << "  status = xnn_define_multiply2(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], ids[#{tid[outs[0]]}], 0);"
        when "Div"
          lines << "  status = xnn_define_divide2(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], ids[#{tid[outs[0]]}], 0);"
        when "Relu"
          lines << "  status = xnn_define_clamp(m->subgraph, 0.0f, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[outs[0]]}], 0);"
        when "Sigmoid"
          lines << "  status = xnn_define_sigmoid(m->subgraph, ids[#{tid[inps[0]]}], ids[#{tid[outs[0]]}], 0);"
        when "GlobalAveragePool"
          lines << "  status = xnn_define_global_average_pooling_2d(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[outs[0]]}], 0);"
        when "Gemm", "MatMul"
          b_id = inps.length >= 3 && inps[2] && !inps[2].empty? ? "ids[#{tid[inps[2]]}]" : "XNN_INVALID_VALUE_ID"
          lines << "  status = xnn_define_fully_connected(m->subgraph, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], #{b_id}, ids[#{tid[outs[0]]}], 0);"
        when "Conv"
          wsh = shapes[inps[1]] || inits[inps[1]][:shape]
          oc, ic_g, kh, kw = wsh
          st = attr_get(attrs, :strides, [1, 1])
          dil = attr_get(attrs, :dilations, [1, 1])
          pads = attr_get(attrs, :pads, [0, 0, 0, 0])
          grp = attr_get(attrs, :group, 1).to_i
          b_id = inps.length >= 3 && inps[2] && !inps[2].empty? ? "ids[#{tid[inps[2]]}]" : "XNN_INVALID_VALUE_ID"
          lines << "  status = xnn_define_convolution_2d(m->subgraph, #{pads[0]}, #{pads[3]}, #{pads[2]}, #{pads[1]}, #{kh}, #{kw}, #{st[0]}, #{st[1]}, #{dil[0]}, #{dil[1]}, #{grp}, #{ic_g}, #{oc / grp}, -INFINITY, INFINITY, ids[#{tid[inps[0]]}], ids[#{tid[inps[1]]}], #{b_id}, ids[#{tid[outs[0]]}], 0);"
        when "Reshape", "Flatten"
          ish = shapes[inps[0]]
          if ish && ish.length == 4 && !(ish[2] == 1 && ish[3] == 1)
            raise ArgumentError, "XNNPACK codegen v1 rejects layout-unsafe #{op} on 4D tensor #{inps[0].inspect} with H=#{ish[2]}, W=#{ish[3]} (requires 1x1 spatial dims)"
          end

          osh = shapes[outs[0]]
          lines << "  { const size_t new_dims[] = { #{osh.join(', ')} }; status = xnn_define_static_reshape(m->subgraph, #{osh.length}, new_dims, ids[#{tid[inps[0]]}], ids[#{tid[outs[0]]}], 0); }"
        end
        lines << "  if (status != xnn_status_success) return status;"
      end

      lines << "  return xnn_create_runtime_v3(m->subgraph, NULL, NULL, 0, &m->runtime);"
      lines << "}"
      lines << ""
      lines << "enum xnn_status #{function_prefix}_run(#{function_prefix}_model_t *m, size_t n_ext, const struct xnn_external_value *ext) {"
      lines << "  enum xnn_status status = xnn_setup_runtime(m->runtime, n_ext, ext);"
      lines << "  if (status != xnn_status_success) return status;"
      lines << "  return xnn_invoke_runtime(m->runtime);"
      lines << "}"
      lines << ""
      lines << "void #{function_prefix}_destroy(#{function_prefix}_model_t *m) {"
      lines << "  if (m->runtime) xnn_delete_runtime(m->runtime);"
      lines << "  if (m->subgraph) xnn_delete_subgraph(m->subgraph);"
      lines << "}"
      lines.join("\n") + "\n"
    end
  end
end
