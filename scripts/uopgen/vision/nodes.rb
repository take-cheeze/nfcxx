# frozen_string_literal: true
# The operators of the custom domains and their lowering to ai.onnx: the core of scripts/vision_onnx.py in Ruby.
# A filter that the proved compiler (lean/Vision) has is a line of its text interface (OPS); one that is written on planes with
# Ints is registered with `written`. `define` and `build_custom` (the --custom route) are define.rb.
require "open3"
require_relative "ints"

module UopGen
  module Vision
    ROOT = File.expand_path("../../..", __dir__)
    CV = "nfcxx.opencv"
    FF = "nfcxx.ffmpeg"
    DOMAINS = [CV, FF].freeze
    OPSET = 18
    IR = 10

    module Nodes
      module_function

      def ints(v) = v.map { |i| i.to_i.to_s }.join(" ")

      def radius(n)
        raise Error, "the size of a window is odd, not #{n}" if n < 1 || n.even?

        n / 2
      end

      def side(k)
        n = Math.sqrt(k.size).round
        raise Error, "#{k.size} weights are no square" unless n * n == k.size

        n
      end

      def flip(a)
        raise Error, "flipCode is 0 or 1; -1 is both, one after the other" unless [0, 1].include?(a["flipCode"])

        %w[vflip hflip][a["flipCode"]]
      end

      def convolution(a)
        k = a["matrix"]
        rdiv = Vision.f32(a["rdiv"])
        bias = a["bias"].to_f
        raise Error, "rdiv is positive: what ffmpeg uses, 1 / sum when it is not given" unless rdiv.finite? && rdiv > 0

        r = rdiv.to_r
        b = bias.to_r
        both = [r.denominator, b.denominator].max # powers of two
        "ff.convolution #{a['border']} #{radius(side(k))} #{r.numerator * (both / r.denominator)} #{both.bit_length - 1} " \
          "#{b.numerator * (both / b.denominator)} #{ints(k)}"
      end

      # [domain, name] -> [attributes, attributes -> line of a request]
      OPS = {
        [CV, "BitwiseNot"] => [[], ->(_) { "negate" }],
        [CV, "LUT"] => [["table"], ->(a) { "table #{Nodes.ints(a['table'])}" }],
        [CV, "Threshold"] => [%w[thresh maxval type], ->(a) { "threshold #{a['type']} #{a['thresh']} #{a['maxval']}" }],
        [CV, "Flip"] => [["flipCode"], ->(a) { Nodes.flip(a) }],
        [CV, "Transpose"] => [[], ->(_) { "transpose" }],
        [CV, "CopyMakeBorder"] => [%w[top bottom left right borderType],
                                   ->(a) { "border #{a['borderType']} #{a['top']} #{a['bottom']} #{a['left']} #{a['right']}" }],
        [CV, "GaussianBlur"] => [["ksize"], ->(a) { "cv.gaussian #{a['ksize']}" }],
        [CV, "Blur"] => [["ksize"], ->(a) { "cv.blur #{Nodes.radius(a['ksize'])}" }],
        [CV, "Filter2D"] => [%w[kernel divisor],
                             ->(a) { "cv.filter2d #{Nodes.radius(Nodes.side(a['kernel']))} #{a['divisor']} #{Nodes.ints(a['kernel'])}" }],
        [CV, "Erode"] => [["ksize"], ->(a) { "cv.erode #{Nodes.radius(a['ksize'])}" }],
        [CV, "Dilate"] => [["ksize"], ->(a) { "cv.dilate #{Nodes.radius(a['ksize'])}" }],
        [FF, "negate"] => [[], ->(_) { "negate" }],
        [FF, "lut"] => [["table"], ->(a) { "table #{Nodes.ints(a['table'])}" }],
        [FF, "hflip"] => [[], ->(_) { "hflip" }],
        [FF, "vflip"] => [[], ->(_) { "vflip" }],
        [FF, "transpose"] => [[], ->(_) { "transpose" }],
        [FF, "crop"] => [%w[x y w h], ->(a) { "crop #{a['y']} #{a['x']} #{a['h']} #{a['w']}" }],
        [FF, "convolution"] => [%w[matrix rdiv bias border], ->(a) { Nodes.convolution(a) }],
        [FF, "erosion"] => [[], ->(_) { "ff.erosion" }],
        [FF, "dilation"] => [[], ->(_) { "ff.dilation" }]
      }.freeze

      # [domain, name] -> [attributes, ->(ints, planes, attributes) { planes }]
      WRITTEN = {}

      # Registers an operator on planes, as WRITTEN of a Python module has it
      def written(name, attrs = [], domain: FF, &f)
        WRITTEN[[domain, name]] = [attrs.map(&:to_s), f]
      end

      # A node of the operator; its attributes are all given. inp, out: a name, or the names of the planes. Floats are rounded
      # to float32, as protobuf's attribute holds them.
      def custom_node(domain, name, inp, out, **attrs)
        want = (WRITTEN[[domain, name]] || OPS.fetch([domain, name]) { raise unsupported(name) })[0]
        attrs = attrs.to_h { |k, v| [k.to_s, v.is_a?(Float) ? Vision.f32(v) : v == true ? 1 : v == false ? 0 : v] }
        raise Error, "#{domain}::#{name} has the attributes #{want.empty? ? 'none' : want.join(', ')}" unless attrs.keys.sort == want.sort

        OnnxModel::Node.new(name, domain, "", Array(inp).dup, Array(out).dup, attrs.sort.to_h) # as helper.make_node writes them
      end

      # an operator of a module that is not ported
      def unsupported(name) = Error.new("the operator #{name} is not supported (there are #{WRITTEN.keys.map(&:last).sort.join(', ')})")

      def written?(node) = WRITTEN.key?([node.domain, node.op_type])

      # The line of a request that a custom node stands for.
      def filter_of(node)
        want, line = OPS.fetch([node.domain, node.op_type]) { raise Error, "no operator #{node.domain}::#{node.op_type}" }
        unless node.attrs.keys.sort == want.sort && node.inputs.size == 1 && node.outputs.size == 1
          raise Error, "#{node.domain}::#{node.op_type} has one input, one output and the attributes #{want.join(', ')}"
        end

        line.call(node.attrs)
      end

      # The custom node for the line of a request.
      def node_of(line, inp, out)
        name, *args = line.split
        kind = %w[threshold border ff.convolution].include?(name) && !args.empty? ? args.shift : nil
        n = args.map { |a| Integer(a, 10) }
        case name
        when "table" then custom_node(CV, "LUT", inp, out, table: n)
        when "threshold" then custom_node(CV, "Threshold", inp, out, type: kind, thresh: n[0], maxval: n[1])
        when "border" then custom_node(CV, "CopyMakeBorder", inp, out, borderType: kind, top: n[0], bottom: n[1], left: n[2], right: n[3])
        when "cv.gaussian", "cv.blur", "cv.erode", "cv.dilate"
          op = { "cv.gaussian" => "GaussianBlur", "cv.blur" => "Blur", "cv.erode" => "Erode", "cv.dilate" => "Dilate" }[name]
          custom_node(CV, op, inp, out, ksize: op == "GaussianBlur" ? n[0] : 2 * n[0] + 1)
        when "cv.filter2d" then custom_node(CV, "Filter2D", inp, out, divisor: n[1], kernel: n[2..])
        when "crop" then custom_node(FF, "crop", inp, out, y: n[0], x: n[1], h: n[2], w: n[3])
        when "ff.convolution"
          custom_node(FF, "convolution", inp, out, border: kind, rdiv: Math.ldexp(n[1].to_f, -n[2]),
                                                   bias: Math.ldexp(n[3].to_f, -n[2]), matrix: n[4..])
        when "negate", "hflip", "vflip", "transpose", "ff.erosion", "ff.dilation"
          custom_node(FF, name.delete_prefix("ff."), inp, out)
        else raise Error, "not a filter: #{line[0, 60]}"
        end
      end

      # --- The compiler's answers as ONNX.

      COMPILED = {}

      def compile_text(size, filters)
        exe = ENV["VISION_ONNX"] || File.join(ROOT, "lean/.lake/build/bin/vision_onnx")
        COMPILED[[exe, size, filters]] ||= begin
          out, err, _ = Open3.capture3(exe, "#{size[0]} #{size[1]}", *filters)
          raise Error, (out.empty? ? err : out).strip unless out.start_with?("ok")

          out
        rescue Errno::ENOENT
          raise Error, "no compiler at #{exe} (cd lean && lake build vision_onnx)"
        end
      end

      DTYPES = { "u8" => :uint8, "i8" => :int8, "i32" => :int32, "i64" => :int64 }.freeze

      # [size of the result, nodes, initializers] from the value `inp` to `out`; every other name starts with `prefix`.
      def parts(text, inp, out, prefix = "")
        lines = text.lines(chomp: true)
        out_size = lines[0].split.drop(1).map(&:to_i)
        nodes = []
        inits = []
        last = "v0"
        lines.drop(1).each do |line|
          kind, rest = line.split(" ", 2)
          if kind == "i"
            name, dtype, dims, *vals = rest.split
            shape = dims == "-" ? [] : dims.split(",").map(&:to_i)
            inits << if dtype == "f32"
                       Onnx.tensor(name, [Vision.f32(Math.ldexp(vals[0].to_i.to_f, -vals[1].to_i))], :float32, [])
                     else
                       Onnx.tensor(name, vals.map(&:to_i), DTYPES.fetch(dtype), shape)
                     end
          else
            left, right = rest.split(";", 2)
            op, last, *ins = left.split
            attrs = right.split.to_h do |a|
              key, vals = a.split("=")
              vals = vals.split(",").map(&:to_i)
              [key.to_sym, vals.size > 1 ? vals : vals[0]]
            end
            nodes << Onnx.node(op, ins, [last], **attrs)
          end
        end
        nodes, last = [Onnx.node("Identity", ["v0"], ["v1"])], "v1" if nodes.empty?
        names = { "v0" => inp, last => out }
        nodes.each do |n|
          n.inputs.map! { |i| names.fetch(i) { prefix + i } }
          n.outputs.map! { |o| names.fetch(o) { prefix + o } }
        end
        inits.each { |t| t.name = prefix + t.name }
        [out_size, nodes, inits]
      end

      # [sizes of the results, nodes, initializers] of a node of WRITTEN for inputs of these sizes.
      def write(node, sizes, prefix = "")
        want, f = WRITTEN.fetch([node.domain, node.op_type]) { raise unsupported(node.op_type) }
        raise Error, "#{node.domain}::#{node.op_type} has the attributes #{want.join(', ')}" unless node.attrs.keys.sort == want.sort

        g = Ints.new(prefix)
        begin
          got = f.call(g, node.inputs.zip(sizes).map { |n, s| g.image(n, s) }, node.attrs)
        rescue RangeLeft => e
          raise Error, "#{node.op_type}: these weights leave 32 bits (#{e.message})"
        end
        unless got.size == node.outputs.size
          raise Error, "#{node.domain}::#{node.op_type} has #{got.size} outputs here, not #{node.outputs.size}"
        end

        sizes = got.map(&:size)
        [sizes, *g.finish(got, node.outputs)]
      end

      # The sizes of the model's images: of its inputs, of what the custom nodes make, and of what the standard operators that
      # frame_model writes make of them (Python has ONNX's shape inference for these).
      class Sizes
        def initialize(model)
          @nodes = model.graph.nodes
          @known = {}
          [*model.graph.inputs, *model.graph.value_info.values, *model.graph.outputs].each do |v|
            @known[v.name] ||= [v.dtype, v.dims] if v.dims && !v.dims.empty? && v.dims.all?(Integer)
          end
          @made = {}
          @nodes.each { |n| n.outputs.each { |o| @made[o] = n } }
        end

        def shape(name)
          return @known[name] if @known.key?(name)

          n = @made[name]
          return unless n

          got = case n.op_type
                when "Identity" then shape(n.inputs[0])
                when "Cast"
                  _, d = shape(n.inputs[0])
                  d && [n.attrs["to"], d]
                when "Add", "Sub", "Max", "Min", "BitwiseAnd", "BitwiseOr", "BitwiseXor" # an image and one, or a number
                  n.inputs.filter_map { |i| shape(i) }.first
                when "Constant" then [n.attrs["value"].dtype, n.attrs["value"].dims]
                when "Transpose"
                  e, d = shape(n.inputs[0])
                  d && [e, n.attrs["perm"].map { |p| d[p] }]
                when "Split"
                  e, d = shape(n.inputs[0])
                  axis = n.attrs["axis"]
                  d && [e, d.each_with_index.map { |v, i| i == axis ? v / n.attrs["num_outputs"] : v }]
                when "Concat"
                  all = n.inputs.map { |i| shape(i) }
                  axis = n.attrs["axis"]
                  all.all? && [all[0][0], all[0][1].each_with_index.map { |v, i| i == axis ? all.sum { |_, d| d[i] } : v }]
                end
          @known[name] = got if got
        end

        def image(name)
          elem, d = shape(name)
          unless elem == Onnx::UINT8 && d.size == 4 && d[0, 2] == [1, 1]
            raise Error, "the input #{name} of a filter must be known to be uint8 of shape [1, 1, H, W], with H and W fixed"
          end

          d[2..]
        end

        def set(name, size) = @known[name] = [Onnx::UINT8, [1, 1, *size]]
      end

      # What the subgraphs of a node read or give: they may name any value.
      def read_inside(node, into)
        node.attrs.each_value do |a|
          next unless a.is_a?(OnnxModel::Graph)

          a.nodes.each do |m|
            m.inputs.each { |name| into[name] = true }
            read_inside(m, into)
          end
          a.outputs.each { |v| into[v.name] = true }
        end
      end

      # A model without custom nodes, in place. Filters in a row, with nothing else reading what is between them, are fused.
      # -> the sizes of its images
      def lower(model, keep_imports: false)
        g = model.graph
        readers = {}
        inside = g.outputs.to_h { |v| [v.name, true] }
        g.nodes.each_with_index do |n, i|
          n.inputs.each { |name| (readers[name] ||= []) << i }
          read_inside(n, inside)
        end
        sizes = Sizes.new(model)
        nodes = []
        taken = {}
        count = 0
        inits = g.initializers
        g.nodes.each_with_index do |node, i|
          next if taken[i]

          unless DOMAINS.include?(node.domain)
            nodes << node
            next
          end
          if written?(node)
            size, new, made = write(node, node.inputs.map { |x| sizes.image(x) }, "vision_#{count}_#{node.outputs[0]}_")
            count += 1
            nodes.concat(new)
            made.each { |t| inits[t.name] = t }
            node.outputs.zip(size) { |name, s| sizes.set(name, s) }
            next
          end
          chain = [node]
          while !inside[chain[-1].outputs[0]] && readers.fetch(chain[-1].outputs[0], []).size == 1
            j = readers[chain[-1].outputs[0]][0]
            following = g.nodes[j]
            break if !DOMAINS.include?(following.domain) || written?(following)

            taken[j] = true
            chain << following
          end
          text = compile_text(sizes.image(node.inputs[0]), chain.map { |n| filter_of(n) })
          last = chain[-1].outputs[0]
          size, new, made = parts(text, node.inputs[0], last, "vision_#{count}_#{last}_")
          count += 1
          nodes.concat(new)
          made.each { |t| inits[t.name] = t }
          sizes.set(last, size)
        end
        g.nodes = nodes
        model.opsets = model.opsets.reject { |d, _| DOMAINS.include?(d) } unless keep_imports
        sizes
      end

      # What a model imports whose custom nodes are not defined yet.
      def imports = { "" => OPSET, CV => 1, FF => 1 }
    end
  end
end
