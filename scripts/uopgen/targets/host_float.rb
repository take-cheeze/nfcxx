# frozen_string_literal: true
# float image graphs (scripts/uopgen/vision/filters/float.rb) as one C program for the host, with the API of host_image.rb.
# docs/notes/vision-onnx.md
#
# Every value is an image [1, 1, H, W] or a number, and every operator works on one pixel at a time, so the program is one loop
# over the pixels with a variable for each node. Each operation is rounded on its own, as in ONNX: the C compiler must not
# contract them, and may not assume that there are no NaNs, infinities or negative zeros (scripts/uopgen/vision/host.rb has the
# flags). What is not known here is refused.
require_relative "onnx_model"

module UopGen
  module HostFloat
    OM = OnnxModel
    class Error < ArgumentError; end

    TYPES = { OM::FLOAT => "float", OM::DOUBLE => "double" }.freeze
    BINARY = { "Add" => "+", "Sub" => "-", "Mul" => "*", "Div" => "/" }.freeze
    COMPARE = { "Greater" => ">", "Less" => "<", "LessOrEqual" => "<=" }.freeze

    module_function

    def literal(x, type)
      s = if x.nan? then "__builtin_nan(\"\")"
          elsif x.infinite? then x.positive? ? "__builtin_inf()" : "-__builtin_inf()"
          else format("%a", x)
          end
      type == "float" ? "(float)#{s}" : s
    end

    def constant(t)
      type = TYPES[t.dtype] or raise Error, "a constant that is no float"
      raise Error, "a constant that is no number" unless t.size == 1

      [literal(t.data.unpack1(type == "float" ? "e" : "E"), type), type]
    end

    def image(v)
      d = v.dims
      raise Error, "#{v.name} is no float image [1, 1, H, W]" unless v.dtype == OM::FLOAT && d.size == 4 && d.all?(Integer) && d[0] == 1 && d[1] == 1 && d.min.positive?

      d[2, 2]
    end

    def render(model)
      g = model.graph
      sizes = [*g.inputs, *g.outputs].map { |v| image(v) }
      raise Error, "float images of several sizes" unless sizes.uniq.size == 1

      h, w = sizes[0]
      values = g.initializers.transform_values { |t| constant(t) }
      pictures = [] # constants of the images' size: [name, its numbers]
      g.inputs.each_with_index { |v, i| values[v.name] = ["x#{i}[i]", "float"] }
      body = []
      g.nodes.each do |n|
        t = n.op_type == "Constant" && n["value"]
        if t && t.size > 1
          raise Error, "a constant picture that is no float32 image of the size of the frames" unless TYPES[t.dtype] == "float" && t.dims == [1, 1, h, w]

          values[n.outputs[0]] = ["k#{pictures.size}[i]", "float"]
          pictures << ["k#{pictures.size}", t.data.unpack("e*")]
        else
          node(n, values, body)
        end
      end
      g.outputs.each_with_index do |v, i|
        e, type = values.fetch(v.name)
        raise Error, "the output #{v.name} is not float" unless type == "float"

        body << "y#{i}[i] = #{e};"
      end
      emit(g.inputs.size, g.outputs.size, h, w, body, pictures)
    end

    def node(n, values, body)
      raise Error, "the operator #{n.op_type} of float images" unless ["", "ai.onnx"].include?(n.domain) && n.outputs.size == 1

      out = n.outputs[0]
      return values[out] = constant(n["value"]) if n.op_type == "Constant"

      args = n.inputs.map { |x| values.fetch(x) { raise Error, "#{x} is not there" } }
      e, t = expression(n, args)
      name = "v#{body.size}"
      body << "const #{t == "bool" ? "int" : t} #{name} = #{e};"
      values[out] = [name, t]
    end

    def expression(n, a)
      op, types = n.op_type, a.map(&:last)
      if (c = BINARY[op] || COMPARE[op])
        raise Error, "#{op} of #{types.join(" and ")}" unless types.size == 2 && types.uniq.size == 1 && types[0] != "bool"

        ["#{a[0][0]} #{c} #{a[1][0]}", COMPARE[op] ? "bool" : types[0]]
      elsif op == "Where"
        raise Error, "Where of #{types.join(", ")}" unless types[0] == "bool" && types[1] == types[2]

        ["#{a[0][0]} ? #{a[1][0]} : #{a[2][0]}", types[1]]
      elsif op == "Cast"
        type = TYPES[n["to"]] or raise Error, "Cast to the type #{n["to"]}"
        ["(#{type})#{a[0][0]}", type]
      elsif op == "Identity"
        a[0]
      else
        raise Error, "the operator #{op} of float images"
      end
    end

    def emit(inputs, outputs, h, w, body, pictures = [])
      from = (0...inputs).map { |i| "const float *restrict x#{i}" } + pictures.map { |k, _| "const float *restrict #{k}" }
      to = (0...outputs).map { |i| "float *restrict y#{i}" }
      tables = pictures.map do |k, v|
        "static const float t#{k}[] = {#{v.map { |x| literal(x, "float") }.each_slice(8).map { |r| r.join(", ") }.join(",\n")}};\n"
      end
      call = (0...inputs).map { |i| "(const float *)in[#{i}] + y * #{w}L" } + pictures.map { |k, _| "t#{k} + y * #{w}L" } + (0...outputs).map { |i| "(float *)out[#{i}] + y * #{w}L" }
      <<~C
        // float image
        #include <stdint.h>
        #include <stdlib.h>
        #ifdef _OPENMP
        #include <omp.h>
        #endif

        typedef struct { int threads; } image_plan;
        #{tables.join}
        static void image_row(#{(from + to).join(", ")}) {
          #ifdef _OPENMP
          #pragma omp simd
          #endif
          for (long i = 0; i < #{w}; i++) {
            #{body.join("\n    ")}
          }
        }

        void image_free(image_plan *p) { free(p); }

        image_plan *image_new(int threads) {
          image_plan *p = malloc(sizeof *p);
          if (p) p->threads = threads < 1 ? 1 : threads;
          return p;
        }

        void image_run(image_plan *p, const uint8_t *const in[#{inputs}], uint8_t *const out[#{outputs}]) {
          #ifdef _OPENMP
          #pragma omp parallel for num_threads(p->threads) schedule(static)
          #endif
          for (long y = 0; y < #{h}; y++)
            image_row(#{call.join(", ")});
        }
      C
    end
  end
end

if $PROGRAM_NAME == __FILE__
  begin
    $stdout.write(UopGen::HostFloat.render(UopGen::OnnxModel.load(ARGV.fetch(0) { abort "usage: host_float.rb MODEL.onnx > out.c" })))
  rescue UopGen::HostFloat::Error, UopGen::OnnxModel::Error => e
    abort "host_float: #{e.message}"
  end
end
