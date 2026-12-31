# frozen_string_literal: true
# define, build, build_custom and --lower of scripts/vision_onnx.py: models with custom nodes and their functions, and model
# files whose custom nodes are lowered. A model of a file is rewritten field by field, so that what is not touched (metadata,
# other functions, other nodes) stays byte for byte as it was. The same command line as the Python script:
#   define.rb -o OUT.onnx [--custom] "H W" FILTER...  |  --lower IN.onnx  |  --define IN.onnx  |  --ops
require_relative "nodes"

module UopGen
  module Vision
    # The fields of a protobuf message as [number, the field's bytes, its payload if length-delimited]
    module Wire
      module_function

      def fields(bytes)
        r = OnnxModel::Reader.new(bytes)
        out = []
        r.each do |f, w, v|
          s = "".b
          case w
          when 0 then Onnx.int(s, f, v)
          when 2 then Onnx.bytes(s, f, v)
          else
            Onnx.key(s, f, w)
            s << v
          end
          out << [f, s, w == 2 ? v : nil]
        end
        out
      end

      # as protobuf writes a message: by the fields' numbers, fields of one number in their order
      def join(fields) = fields.each_with_index.sort_by { |(f, _), i| [f, i] }.map { |(_, s), _| s }.join.b

      def field(number)
        s = "".b
        yield s
        [number, s]
      end

      def string(number, text) = field(number) { |s| Onnx.bytes(s, number, text) }
      def message(number)
        sub = "".b
        yield sub
        field(number) { |s| Onnx.bytes(s, number, sub) } + [sub]
      end
    end

    module Define
      module_function

      def node_bytes(n) = "".b.tap { |s| Onnx.write_node(s, n) }

      def constant(t) = Onnx.node("Constant", [], [t.name], value: t)

      def build(size, filters)
        _, nodes, inits, out_size = built(size, filters)
        graph = Onnx.graph(nodes, "vision", [image("x", size)], [image("y", out_size)], inits)
        Onnx.serialize(Onnx.model(graph, { "" => OPSET }, 8))
      end

      def built(size, filters)
        out_size, nodes, inits = Nodes.parts(Nodes.compile_text(size, filters), "x", "y")
        [nil, nodes, inits, out_size]
      end

      def image(name, size) = Onnx.value(name, Onnx::UINT8, [1, 1, *size])

      def build_custom(size, filters)
        names = ["x", *(1...filters.size).map { |i| "t#{i}" }, "y"]
        nodes = filters.each_with_index.map { |f, i| Nodes.node_of(f, names[i], names[i + 1]) }
        raise Error, "no filters" if nodes.empty?

        graph = Onnx.graph(nodes, "vision", [image("x", size)], [Onnx.value("y", Onnx::UINT8, nil)])
        define(Onnx.serialize(Onnx.model(graph, Nodes.imports, IR)))
      end

      # Refuses custom nodes inside the body of an If or a Loop.
      def ours(graph, top = true)
        graph.nodes.each do |n|
          if !top && DOMAINS.include?(n.domain)
            raise Error, "#{n.domain}::#{n.op_type} in a subgraph is not supported"
          end

          n.attrs.each_value { |a| ours(a, false) if a.is_a?(OnnxModel::Graph) }
        end
      end

      def parsed(bytes)
        m = OnnxModel.parse(bytes)
        ours(m.graph)
        Onnx.model(m.graph, m.opsets, m.ir_version)
      end

      # A model file in its parts: the model's and the graph's fields
      class File_
        attr_reader :top, :graph, :model

        def initialize(bytes)
          @top = Wire.fields(bytes)
          @graph = Wire.fields(@top.find { |f| f[0] == 7 }&.fetch(2) || raise(Error, "no graph"))
          @model = Define.parsed(bytes)
        end

        def domain_of(fields) = Wire.fields(fields).select { |f| f[0] == 10 }.last&.fetch(2).to_s

        def functions = top.select { |f| f[0] == 25 && !DOMAINS.include?(domain_of(f[2])) }

        # -> the model's bytes, with these node and initializer fields, value_info fields and functions
        def rewritten(nodes, inits, values, functions, ir, sizes)
          g = graph.reject { |f| [1, 5, 13].include?(f[0]) }
          g = g.map { |f| f[0] == 12 ? filled(f, sizes) : f }
          g += nodes.map { |b| Wire.message(1) { |m| m << b } }
          g += graph.select { |f| f[0] == 5 } + inits.map { |t| Wire.message(5) { |m| Onnx.write_tensor(m, t) } }
          g += values
          out = top.reject { |f| [1, 7, 8, 25].include?(f[0]) }
          out << Wire.field(1) { |s| Onnx.int(s, 1, ir) }
          out << Wire.message(7) { |m| m << Wire.join(g) }
          out += imports(nodes, functions)
          out += functions
          Wire.join(out)
        end

        # a graph output without a shape gets the one that is known
        def filled(field, sizes)
          v = OnnxModel.parse_value(field[2])
          got = sizes.shape(v.name)
          return field unless v.dims.empty? && got

          Wire.message(12) { |m| Onnx.write_value(m, Onnx.value(v.name, got[0], got[1])) }
        end

        def imports(nodes, functions)
          used = nodes.map { |b| Wire.fields(b).select { |f| f[0] == 7 }.last&.fetch(2).to_s } +
                 functions.map { |f| domain_of(f[2]) }
          keep = model.opsets.reject { |d, _| DOMAINS.include?(d) }.to_a
          keep += DOMAINS.select { |d| used.include?(d) }.map { |d| [d, 1] }
          keep.each do |d, version|
            next unless ["", "ai.onnx"].include?(d) && version < OPSET

            raise Error, "the model has opset #{version}; the filters need #{OPSET} (onnx.version_converter)"
          end
          keep.map do |d, version|
            Wire.message(8) do |m|
              Onnx.bytes(m, 1, d)
              Onnx.int(m, 2, version)
            end
          end
        end

        def nodes_raw = graph.select { |f| f[0] == 1 }.map { |f| f[2] }
      end

      def function(node_name, domain, inputs, outputs, body, attributes, overload, doc = nil)
        fields = [Wire.string(1, node_name), Wire.string(10, domain), Wire.string(13, overload)]
        fields += inputs.map { |i| Wire.string(4, i) } + outputs.map { |o| Wire.string(5, o) }
        fields += body.map { |n| Wire.message(7) { |m| Onnx.write_node(m, n) } }
        fields << Wire.message(9) do |m|
          Onnx.bytes(m, 1, "")
          Onnx.int(m, 2, OPSET)
        end
        fields += attributes.map { |a| Wire.string(6, a) }
        fields << Wire.string(8, doc) if doc
        Wire.message(25) { |m| m << Wire.join(fields) }
      end

      # Bytes of a model -> a copy in which every custom node has its definition, for the size of its input, as a function.
      def define(bytes)
        file = File_.new(bytes)
        model = file.model
        sizes = Nodes::Sizes.new(model)
        functions = file.functions
        done = {}
        nodes = file.nodes_raw.zip(model.graph.nodes).map do |raw, node|
          next raw unless DOMAINS.include?(node.domain)

          size = sizes.image(node.inputs[0])
          overload, out = Nodes.written?(node) ? define_written(node, sizes, done, functions) : define_line(node, size, done, functions)
          node.outputs.zip(out) { |name, s| sizes.set(name, s) }
          kept = Wire.fields(raw).reject { |f| f[0] == 8 }
          Wire.join(kept << Wire.string(8, overload))
        end
        values = file.graph.select { |f| f[0] == 13 }
        file.rewritten(nodes, [], values, functions, [model.ir_version, IR].max, sizes)
      end

      def define_line(node, size, done, functions)
        line = Nodes.filter_of(node)
        done[[node.domain, node.op_type, line, size]] ||= begin
          overload = "#{size[0]}x#{size[1]}_#{done.size}"
          out_size, nodes, inits = Nodes.parts(Nodes.compile_text(size, [line]), "x", "y")
          doc = line.size < 200 ? line : "#{line[0, 200]}..."
          functions << function(node.op_type, node.domain, ["x"], ["y"], inits.map { |t| constant(t) } + nodes,
                                Nodes::OPS[[node.domain, node.op_type]][0], overload, doc)
          [overload, [out_size]]
        end
      end

      def define_written(node, sizes, done, functions)
        each = node.inputs.map { |i| sizes.image(i) }
        key = [node.domain, node.op_type, node.attrs.sort.inspect, each, node.outputs.size]
        done[key] ||= begin
          ins = (0...node.inputs.size).map { |i| "x#{i}" }
          outs = (0...node.outputs.size).map { |i| "y#{i}" }
          renamed = node.dup
          renamed.inputs = ins
          renamed.outputs = outs
          out_sizes, nodes, inits = Nodes.write(renamed, each)
          overload = "#{each[0][0]}x#{each[0][1]}_#{done.size}"
          functions << function(node.op_type, node.domain, ins, outs, inits.map { |t| constant(t) } + nodes,
                                Nodes::WRITTEN[[node.domain, node.op_type]][0], overload)
          [overload, out_sizes]
        end
      end

      # Bytes of a model -> a copy without custom nodes; filters in a row are fused.
      def lower(bytes)
        file = File_.new(bytes)
        model = file.model
        before = model.graph.nodes
        raw = before.zip(file.nodes_raw).to_h { |n, b| [n.object_id, b] }
        had = model.graph.initializers.keys
        gone = before.select { |n| DOMAINS.include?(n.domain) }.flat_map(&:outputs)
        sizes = Nodes.lower(model, keep_imports: true)
        after = model.graph.nodes
        nodes = after.map { |n| raw[n.object_id] || node_bytes(n) }
        inits = model.graph.initializers.except(*had).values
        gone -= after.flat_map(&:outputs)
        values = file.graph.select { |f| f[0] == 13 && !gone.include?(OnnxModel.parse_value(f[2]).name) }
        file.rewritten(nodes, inits, values, file.functions, model.ir_version, sizes)
      end
    end
  end
end

if $PROGRAM_NAME == __FILE__
  require "optparse"
  $LOADED_FEATURES << File.expand_path(__FILE__) # model.rb requires this file, which must not run again as the program
  require_relative "../vision"
  out = how = input = nil
  parser = OptionParser.new do |o|
    o.banner = "usage: define.rb -o OUT.onnx [--custom] \"H W\" FILTER... | --lower IN | --define IN | --ops"
    o.on("-o OUT.onnx") { |v| out = v }
    o.on("--custom") { how = :custom }
    o.on("--lower IN.onnx") { |v| how, input = :lower, v }
    o.on("--define IN.onnx") { |v| how, input = :define, v }
    o.on("--ops") { how = :ops }
  end
  parser.parse!
  v = UopGen::Vision
  if how == :ops
    v::Nodes::OPS.merge(v::Nodes::WRITTEN).each { |(domain, name), (attrs, _)| puts "#{domain}::#{name}(#{attrs.join(', ')})" }
    exit
  end
  abort parser.banner unless out && (input.nil? != ARGV.empty?)
  begin
    bytes = case how
            when :lower, :define then v::Define.public_send(how, File.binread(input))
            else
              size = ARGV[0].split.map { |s| Integer(s, 10) }
              how == :custom ? v::Define.build_custom(size, ARGV.drop(1)) : v::Define.build(size, ARGV.drop(1))
            end
  rescue v::Error, UopGen::OnnxModel::Error, ArgumentError, Errno::ENOENT => e
    abort "vision_onnx: #{e.message}"
  end
  File.binwrite(out, bytes)
end
