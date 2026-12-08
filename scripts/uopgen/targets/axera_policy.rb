# frozen_string_literal: true
# Axera AX650 quantization policy, TemplateKey, and EditSet schema in Ruby.
#
# Ports TemplateKey, QuantPolicy, weight dtype validation/cost selection,
# weight_dtype_for_record, and Edit/EditSet JSON codecs from
# onnx-simplifier/scripts/axera/tinygrad_ax_backend.py with zero Python/ONNX dependency.
module UopGen
  module AxeraPolicy
    class Error < StandardError; end

    TOOLCHAIN = "pulsar2-7.0-lite"
    ROW_BLOCK = 32

    WEIGHT_DTYPES = %w[s4 s8 fp8_e4m3 fp8_e5m2 fp16 bf16 fp32].freeze
    WEIGHT_PATHS = {
      "build" => %w[s8 fp32].freeze,
      "llm_build" => %w[s4 s8 fp16 bf16 fp8_e4m3 fp8_e5m2 fp32].freeze
    }.freeze

    VALIDATED_WEIGHT_DTYPES = {
      %w[build Conv] => %w[s8].freeze,
      %w[llm_build Linear] => %w[s4 s8 fp16 bf16 fp8_e4m3 fp8_e5m2].freeze
    }.freeze

    LLM_VALIDATED_CIN = {
      "s8" => [256, 512, 2048].freeze,
      "s4" => [256, 512, 2048].freeze,
      "bf16" => [256, 512, 2048].freeze,
      "fp16" => [256, 512].freeze,
      "fp8_e4m3" => [256, 512].freeze,
      "fp8_e5m2" => [256, 512].freeze
    }.freeze

    DTYPE_ALIASES = WEIGHT_DTYPES.each_with_object({}) { |d, h| h[d] = d }.merge(
      "float32" => "fp32", "float" => "fp32",
      "float16" => "fp16", "half" => "fp16",
      "bfloat16" => "bf16", "__bf16" => "bf16",
      "int8" => "s8", "signed char" => "s8",
      "int4" => "s4",
      "fp8e4m3" => "fp8_e4m3", "float8_e4m3" => "fp8_e4m3",
      "fp8e5m2" => "fp8_e5m2", "float8_e5m2" => "fp8_e5m2"
    ).freeze

    WEIGHT_OPS = %w[Conv Gemm MatMul].freeze

    class TemplateKey
      attr_reader :op, :shapes, :attrs, :dtypes, :calibration_class, :toolchain, :weight_dtype

      def initialize(op:, shapes:, attrs: {}, dtypes: ["float32"], calibration_class: "", toolchain: TOOLCHAIN, weight_dtype: "")
        @op = op.to_s
        @shapes = shapes.map { |s| s.map(&:to_i).freeze }.freeze
        @attrs = attrs.transform_keys(&:to_s).sort.to_h.freeze
        @dtypes = dtypes.map(&:to_s).freeze
        @calibration_class = calibration_class.to_s
        @toolchain = toolchain.to_s
        @weight_dtype = weight_dtype.to_s
      end

      def attr(name, default = nil)
        @attrs.fetch(name.to_s, default)
      end

      def to_h
        {
          "op" => @op,
          "shapes" => @shapes.map(&:dup),
          "attrs" => @attrs,
          "dtypes" => @dtypes.dup,
          "calibration_class" => @calibration_class,
          "toolchain" => @toolchain,
          "weight_dtype" => @weight_dtype
        }
      end

      def self.from_h(d)
        new(
          op: d.fetch("op"),
          shapes: d.fetch("shapes"),
          attrs: d.fetch("attrs", {}),
          dtypes: d.fetch("dtypes", ["float32"]),
          calibration_class: d.fetch("calibration_class", ""),
          toolchain: d.fetch("toolchain", TOOLCHAIN),
          weight_dtype: d.fetch("weight_dtype", "")
        )
      end

      def ==(other)
        other.is_a?(TemplateKey) && to_h == other.to_h
      end
      alias eql? ==

      def hash
        to_h.hash
      end
    end

    def self.axera_weight_dtype(dtype)
      out = DTYPE_ALIASES[dtype.to_s]
      raise Error, "no Axera weight type for #{dtype.inspect}" unless out

      out
    end

    def self.validate_weight_choice(path, op, dtype, w_shape: nil, known_conv_shapes: nil)
      dt = axera_weight_dtype(dtype)
      offered = WEIGHT_PATHS[path]
      raise Error, "unknown Pulsar2 path #{path.inspect}; one of #{WEIGHT_PATHS.keys.inspect}" unless offered
      raise Error, "pulsar2 #{path} does not offer #{dt} weights, only #{offered.inspect}" unless offered.include?(dt)

      validated = VALIDATED_WEIGHT_DTYPES[[path, op]] || []
      unless validated.include?(dt)
        raise Error, "#{dt} #{op} weights on pulsar2 #{path} are not decoded (validated: #{validated.inspect})"
      end
      return dt unless w_shape

      shape = w_shape.map(&:to_i)
      if path == "build"
        if known_conv_shapes && !known_conv_shapes.include?(shape)
          raise Error, "no validated #{dt} Conv template for weight #{shape.inspect}"
        end
      else
        unless shape.size == 2 && (shape[0] % ROW_BLOCK).zero?
          raise Error, "Linear weight must be [out, in] with out a multiple of #{ROW_BLOCK}, got #{shape.inspect}"
        end
        unless LLM_VALIDATED_CIN.fetch(dt).include?(shape[1])
          raise Error, "#{dt} was checked at in_features #{LLM_VALIDATED_CIN[dt].inspect}, not #{shape[1]}"
        end
      end
      dt
    end

    # Stored bytes per 32-row llm_build block (weight payload + scale/row-sum tails).
    def self.llm_block_bytes(dt, cin)
      case dt
      when "s4" then ROW_BLOCK * cin / 2 + ROW_BLOCK * 8
      when "s8" then ROW_BLOCK * cin + ROW_BLOCK * 8
      when "fp16", "bf16", "fp8_e4m3", "fp8_e5m2" then ROW_BLOCK * cin * 4
      else raise Error, "unsupported llm_build dtype #{dt.inspect}"
      end
    end

    # Pure-Ruby per-row symmetric quantization / float rounding error estimate.
    def self.dequantize_rows(rows, dt)
      rows.map do |row|
        case dt
        when "s8", "s4"
          qmax = dt == "s8" ? 127.0 : 7.0
          mx = row.map(&:abs).max || 0.0
          step = mx.zero? ? 1.0 : mx / qmax
          row.map { |v| (v / step).round.clamp(-qmax, qmax) * step }
        when "bf16"
          row.map do |v|
            bits = [v.to_f].pack("e").unpack1("V")
            lsb = (bits >> 16) & 1
            rounded = (bits + 0x7fff + lsb) & 0xffff_0000
            [rounded].pack("V").unpack1("e")
          end
        when "fp16"
          row.map do |v|
            # IEEE fp16 has 10-bit mantissa (~1e-3 relative precision)
            next 0.0 if v.zero?
            f, e = Math.frexp(v.to_f)
            Math.ldexp((f * 2048.0).round / 2048.0, e)
          end
        when "fp8_e4m3"
          row.map do |v|
            next 0.0 if v.zero?
            f, e = Math.frexp(v.to_f.clamp(-448.0, 448.0))
            Math.ldexp((f * 16.0).round / 16.0, e)
          end
        when "fp8_e5m2"
          row.map do |v|
            next 0.0 if v.zero?
            f, e = Math.frexp(v.to_f.clamp(-57344.0, 57344.0))
            Math.ldexp((f * 8.0).round / 8.0, e)
          end
        else
          raise Error, "cannot dequantize #{dt.inspect}"
        end
      end
    end

    def self.weight_dtype_costs(rows, path: "llm_build", dtypes: nil)
      cout = rows.size
      cin = rows.first&.size || 0
      w_shape = [cout, cin]
      op = path == "build" ? "Conv" : "Linear"
      names = dtypes ? dtypes.map { |d| axera_weight_dtype(d) }.uniq : VALIDATED_WEIGHT_DTYPES.fetch([path, op], [])
      flat = rows.flatten
      rms = Math.sqrt(flat.sum { |v| v * v } / flat.size.to_f)
      names.map do |dt|
        validate_weight_choice(path, op, dt, w_shape: w_shape)
        nbytes = path == "build" ? flat.size : llm_block_bytes(dt, cin) * (cout / ROW_BLOCK)
        deq = dequantize_rows(rows, dt).flatten
        sq_err = 0.0
        max_abs = 0.0
        flat.zip(deq) do |a, b|
          d = (b - a).abs
          sq_err += d * d
          max_abs = d if d > max_abs
        end
        rel = rms.zero? ? 0.0 : Math.sqrt(sq_err / flat.size.to_f) / rms
        {
          dtype: dt,
          bytes_per_param: nbytes.to_f / flat.size,
          rel_rms_error: rel,
          max_abs_error: max_abs,
          sqnr_db: rel.zero? ? Float::INFINITY : -20.0 * Math.log10(rel)
        }
      end
    end

    def self.choose_weight_dtype(rows, error_budget:, path: "llm_build", dtypes: nil)
      costs = weight_dtype_costs(rows, path: path, dtypes: dtypes)
      ok = costs.select { |c| c[:rel_rms_error] <= error_budget }
      if ok.empty?
        best = costs.min_by { |c| c[:rel_rms_error] }
        raise Error, "no validated dtype within rel_rms_error #{error_budget}; best is #{best[:dtype]} at #{best[:rel_rms_error]}"
      end
      ok.min_by { |c| [c[:bytes_per_param], c[:rel_rms_error]] }[:dtype]
    end

    class QuantPolicy
      attr_reader :default, :path, :overrides, :error_budget

      def initialize(default: "s8", path: "build", overrides: {}, error_budget: nil)
        raise Error, "unknown Pulsar2 path #{path.inspect}" unless WEIGHT_PATHS.key?(path)

        @path = path
        @error_budget = error_budget
        @overrides = overrides.transform_keys(&:to_s).transform_values { |v| normalize(v) }.freeze
        @default = normalize(default)
      end

      def choice_for(op, node: nil)
        return @overrides[node] if node && @overrides.key?(node)

        @overrides.fetch(op.to_s, @default)
      end

      def resolve(op, rows: nil, node: nil)
        path_op = @path == "build" ? op.to_s : "Linear"
        choice = choice_for(op, node: node)
        w_shape = rows ? [rows.size, rows.first.size] : nil
        if choice == "auto"
          raise Error, '"auto" needs weights to choose from' unless rows

          return AxeraPolicy.choose_weight_dtype(rows, error_budget: @error_budget, path: @path)
        end
        AxeraPolicy.validate_weight_choice(@path, path_op, choice, w_shape: w_shape)
      end

      def to_h
        {
          "default" => @default,
          "path" => @path,
          "overrides" => @overrides.dup,
          "error_budget" => @error_budget
        }
      end

      def self.from_h(d)
        new(
          default: d.fetch("default", "s8"),
          path: d.fetch("path", "build"),
          overrides: d.fetch("overrides", {}),
          error_budget: d["error_budget"]
        )
      end

      private

      def normalize(dtype)
        if dtype.to_s == "auto"
          raise Error, '"auto" needs an error_budget' if @error_budget.nil?

          return "auto"
        end
        dt = AxeraPolicy.axera_weight_dtype(dtype)
        unless WEIGHT_PATHS[@path].include?(dt)
          raise Error, "pulsar2 #{@path} does not offer #{dt} weights, only #{WEIGHT_PATHS[@path].inspect}"
        end
        dt
      end
    end

    def self.weight_dtype_for_record(rec, policy)
      op = rec.fetch("op")
      return { weight_dtype: nil, note: "no weight operand" } unless WEIGHT_OPS.include?(op)

      attrs = rec.fetch("attrs", {})
      source = attrs["weight_source"]
      source = "graph_input" if source.nil? && attrs["weight_is_graph_input"]
      return { weight_dtype: nil, note: "record has no weight_source" } if source.nil?
      if source != "initializer"
        return { weight_dtype: nil, note: "weight is #{source.tr('_', ' ')}: runtime tensor, no weight dtype applies" }
      end

      begin
        raise Error, "llm_build has no Conv; use the build path" if policy.path == "llm_build" && op == "Conv"
        path_op = policy.path == "build" ? op : "Linear"
        raise Error, "llm_build Linear weights were decoded for MatMul, not #{op}" if path_op == "Linear" && op != "MatMul"

        choice = policy.choice_for(op, node: rec["name"])
        return { weight_dtype: "auto", note: "chosen when weights are given" } if choice == "auto"

        w_shape = attrs["w"]
        w_shape = w_shape.reverse if path_op == "Linear" && w_shape
        dt = validate_weight_choice(policy.path, path_op, choice, w_shape: w_shape)
        { weight_dtype: dt, note: "validated" }
      rescue Error => e
        { weight_dtype: nil, note: "refused: #{e.message}" }
      end
    end

    # Serializable template edit descriptors (TemplateOnly / GatherIndexEdit / ElementwiseScaleEdit).
    class TemplateOnly
      def validate(key, entry_kind)
        raise Error, "#{key.op} template needs an edit, not TemplateOnly" unless entry_kind == "transpose"

        true
      end

      def to_h
        { "type" => "template_only" }
      end
    end

    class GatherIndexEdit
      attr_reader :indices

      def initialize(indices)
        @indices = indices.map(&:to_i).freeze
      end

      def validate(key, entry_kind)
        raise Error, "GatherIndexEdit applies only to Gather templates" unless entry_kind == "gather"

        width = key.shapes[0][-1]
        raise Error, "index count must match template" unless @indices.size == key.attr("indices")
        raise Error, "indices must lie in [0, #{width})" unless @indices.all? { |i| i >= 0 && i < width }

        true
      end

      def to_h
        { "type" => "gather_indices", "indices" => @indices.dup }
      end
    end

    class ElementwiseScaleEdit
      attr_reader :scales

      def initialize(scales)
        @scales = scales.transform_keys(&:to_s).transform_values(&:to_f).freeze
      end

      def validate(_key, entry_kind)
        unless %w[elementwise binary].include?(entry_kind)
          raise Error, "ElementwiseScaleEdit applies only to elementwise/binary templates"
        end
        raise Error, "scales must all be finite and positive" unless @scales.values.all? { |v| v.finite? && v > 0.0 }

        true
      end

      def to_h
        { "type" => "elementwise_scales", "scales" => @scales.dup }
      end
    end

    def self.edit_from_h(d)
      case d["type"]
      when "template_only" then TemplateOnly.new
      when "gather_indices" then GatherIndexEdit.new(d.fetch("indices"))
      when "elementwise_scales" then ElementwiseScaleEdit.new(d.fetch("scales"))
      else raise Error, "unknown or non-serializable edit #{d['type'].inspect}"
      end
    end

    class EditSet
      attr_reader :edits

      def initialize(edits)
        @edits = edits
      end

      def validate_all(key, entry_kind)
        raise Error, "an EditSet needs at least one edit (TemplateOnly ok)" if @edits.empty?

        @edits.each { |e| e.validate(key, entry_kind) }
        true
      end
    end
  end
end
