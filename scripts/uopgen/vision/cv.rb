# frozen_string_literal: true
# scripts/vision_cv.py in Ruby: OpenCV's functions, on images that write down what is done with them as an ONNX model.
#
#     require "uopgen/vision/cv"
#     CV = UopGen::Vision::OpenCV
#     edges = ->(img) { CV.morphologyEx(CV.GaussianBlur(img, [5, 5], 0), CV::MORPH_GRADIENT, nil) }
#     bytes = CV.trace(edges, [1080, 1920])                 # ai.onnx operators only
#     bytes = CV.trace(edges, [1080, 1920], custom: true)   # nodes of nfcxx.opencv, with their definitions
#     fast = CV.jit(edges)                                  # fast.(string_of_pixels, [1080, 1920]), compiled for each size
#
# The names, arguments and results are OpenCV's, bit for bit, for 8-bit images of one or three channels (a shape of
# [rows, columns, 3]; in the model [1, rows, columns, 3]). What is not so is refused with a Vision::Error.
# An image is cut with `img[rows, columns]` (ranges, nil for all, steps of 1 and -1), mirrored with
# `img[nil, (-1..0).step(-1)]`, one of three channels is `img.channel(c)`; `~img`, `img.T` and `img.shape` are there too.
require_relative "../vision"
require_relative "load"

module UopGen
  module Vision
    module OpenCV
      BORDER_CONSTANT, BORDER_REPLICATE, BORDER_REFLECT, BORDER_WRAP, BORDER_REFLECT_101 = 0, 1, 2, 3, 4
      BORDER_REFLECT101 = BORDER_DEFAULT = BORDER_REFLECT_101
      THRESH_BINARY, THRESH_BINARY_INV, THRESH_TRUNC, THRESH_TOZERO, THRESH_TOZERO_INV = 0, 1, 2, 3, 4
      MORPH_ERODE, MORPH_DILATE, MORPH_OPEN, MORPH_CLOSE, MORPH_GRADIENT, MORPH_TOPHAT, MORPH_BLACKHAT = 0, 1, 2, 3, 4, 5, 6
      MORPH_RECT = 0
      ROTATE_90_CLOCKWISE, ROTATE_180, ROTATE_90_COUNTERCLOCKWISE = 0, 1, 2
      INTERPOLATIONS = %w[INTER_NEAREST INTER_LINEAR INTER_CUBIC INTER_AREA INTER_LANCZOS4 INTER_LINEAR_EXACT INTER_NEAREST_EXACT].freeze
      INTERPOLATIONS.each_with_index { |name, i| const_set(name, i) }
      COLOURS = { "BGR2GRAY" => 6, "RGB2GRAY" => 7, "GRAY2BGR" => 8, "BGR2RGB" => 4, "BGR2YCrCb" => 36, "RGB2YCrCb" => 37,
                  "YCrCb2BGR" => 38, "YCrCb2RGB" => 39, "BGR2HSV" => 40, "RGB2HSV" => 41, "BGR2HSV_FULL" => 66,
                  "RGB2HSV_FULL" => 67, "BGR2YUV" => 82, "RGB2YUV" => 83, "YUV2BGR" => 84, "YUV2RGB" => 85 }.freeze
      COLOURS.each { |name, v| const_set("COLOR_#{name}", v) }
      COLOR_GRAY2RGB, COLOR_RGB2BGR = 8, 4
      BORDERS = { BORDER_REPLICATE => "replicate", BORDER_REFLECT => "reflect", BORDER_WRAP => "wrap",
                  BORDER_REFLECT_101 => "reflect101" }.freeze
      THRESHOLDS = %w[binary binary_inv trunc tozero tozero_inv].freeze

      class Graph
        attr_reader :nodes, :inits

        def initialize
          @nodes, @inits, @count = [], {}, 0
        end

        def name = "t#{@count += 1}"

        def number(v)
          @inits["i32_#{v}"] ||= Onnx.tensor("i32_#{v}", [v], :int32, [])
          "i32_#{v}"
        end

        def op(op, *ins, **attrs)
          out = name
          @nodes << Onnx.node(op, ins, [out], **attrs)
          out
        end
      end

      # An image of a function being traced. names: of its planes, one for each channel. size: [rows, columns].
      class Image
        attr_reader :graph, :names, :size

        def initialize(graph, names, size)
          @graph, @names, @size = graph, Array(names), size[0, 2].map(&:to_i)
        end

        def shape = names.size == 1 ? size : [*size, names.size]
        def ndim = shape.size

        # The operator on each plane.
        def node(name, size = nil, domain: Vision::CV, **attrs)
          outs = names.map { graph.name }
          names.zip(outs) { |i, o| graph.nodes << Nodes.custom_node(domain, name, i, o, **attrs) }
          Image.new(graph, outs, size || self.size)
        end

        # The operator on all planes at once.
        def whole(name, channels, **attrs)
          outs = Array.new(channels) { graph.name }
          graph.nodes << Nodes.custom_node(Vision::CV, name, names, outs, **attrs)
          Image.new(graph, outs, size)
        end

        def lut(values) = node("LUT", table: values.map(&:to_i))

        def ~ = OpenCV.bitwise_not(self)
        def T = OpenCV.transpose(self)
        def copy = self

        def channel(c)
          unless names.size > 1 && c >= -names.size && c < names.size
            raise Error, "the channel #{c}"
          end

          Image.new(graph, names[c], size)
        end

        def [](rows, columns = nil)
          at = []
          flips = []
          [rows, columns].zip(size) do |k, n|
            got = k.nil? ? (0...n).to_a : (0...n).to_a[k]
            steps = got.to_a.each_cons(2).map { |a, b| b - a }.uniq
            unless got && !got.empty? && steps.size <= 1 && steps.all? { |s| s.abs == 1 }
              raise Error, "the slice #{k} of #{n}: only parts that are not empty, and steps of 1 and -1"
            end

            at << [got.min, got.size]
            flips << (steps[0] == -1)
          end
          (y, h), (x, w) = at
          img = self
          img = img.node("crop", [h, w], domain: Vision::FF, y: y, x: x, h: h, w: w) if [h, w] != size
          flips.each_with_index { |on, code| img = img.node("Flip", flipCode: code) if on }
          img
        end
      end

      module_function

      def want(ok, what)
        raise Error, what unless ok
      end

      def odd_square(size, what)
        size = [size, size] if size.is_a?(Integer)
        w, h = size.map(&:to_i)
        want(w == h && w.odd? && w > 0, "#{what}: only squares of an odd size, not #{w}x#{h}")
        w
      end

      def default_border(kind, what) = want(kind == BORDER_DEFAULT, "#{what}: only BORDER_DEFAULT")

      # --- One image

      def bitwise_not(src) = src.node("BitwiseNot")

      def LUT(src, lut) # the same table for each channel
        table = lut.to_a.flatten
        want(table.size == 256 && table.all? { |v| v.is_a?(Integer) && v.between?(0, 255) }, "LUT: a table of 256 uint8")
        src.lut(table)
      end

      def threshold(src, thresh, maxval, type)
        want((0..4).cover?(type), "threshold: only the five plain types")
        t = thresh.floor
        m = maxval.round(half: :even)
        want(t >= 0 && t < 255 && m >= 0 && m <= 255, "threshold: only 0 <= thresh < 255 and 0 <= maxval <= 255")
        want(type < 2 || t == thresh, "threshold: only a whole thresh")
        [t.to_f, src.node("Threshold", type: THRESHOLDS[type], thresh: t, maxval: m)]
      end

      def flip(src, flipCode) # rubocop:disable Naming/VariableName
        return flip(flip(src, 0), 1) if flipCode < 0

        src.node("Flip", flipCode: flipCode > 0 ? 1 : 0)
      end

      def transpose(src) = src.node("Transpose", src.size.reverse)

      def rotate(src, rotateCode)
        want((0..2).cover?(rotateCode), "rotate: the code")
        return flip(src, -1) if rotateCode == ROTATE_180

        flip(transpose(src), rotateCode == ROTATE_90_CLOCKWISE ? 1 : 0)
      end

      def copyMakeBorder(src, top, bottom, left, right, borderType)
        want(BORDERS.key?(borderType), "copyMakeBorder: not the border of a constant")
        src.node("CopyMakeBorder", [src.size[0] + top + bottom, src.size[1] + left + right],
                 top: top, bottom: bottom, left: left, right: right, borderType: BORDERS[borderType])
      end

      def GaussianBlur(src, ksize, sigmaX, sigmaY = 0, borderType = BORDER_DEFAULT)
        default_border(borderType, "GaussianBlur")
        n = odd_square(ksize, "GaussianBlur")
        want(sigmaX == 0 && sigmaY == 0 && [1, 3, 5].include?(n), "GaussianBlur: only (3, 3) and (5, 5) with a sigma of 0")
        n == 1 ? src : src.node("GaussianBlur", ksize: n)
      end

      def blur(src, ksize, anchor = [-1, -1], borderType = BORDER_DEFAULT)
        default_border(borderType, "blur")
        n = odd_square(ksize, "blur")
        want([[-1, -1], [n / 2, n / 2]].include?(anchor.to_a), "blur: only the anchor in the middle")
        n == 1 ? src : src.node("Blur", ksize: n)
      end

      def boxFilter(src, ddepth, ksize, anchor = [-1, -1], normalize = true, borderType = BORDER_DEFAULT)
        want([-1, 0].include?(ddepth) && normalize, "boxFilter: only normalized, to 8 bits")
        blur(src, ksize, anchor, borderType)
      end

      def filter2D(src, ddepth, kernel, anchor = [-1, -1], delta = 0, borderType = BORDER_DEFAULT)
        default_border(borderType, "filter2D")
        k = kernel.to_a
        want([-1, 0].include?(ddepth) && delta == 0 && k.all?(Array) && k.map(&:size).uniq.size == 1,
             "filter2D: only to 8 bits, without delta")
        n = odd_square([k[0].size, k.size], "filter2D")
        want([[-1, -1], [n / 2, n / 2]].include?(anchor.to_a), "filter2D: only the anchor in the middle")
        17.times do |s|
          whole = k.flatten.map { |v| Math.ldexp(v.to_f, s) }
          return src.node("Filter2D", divisor: 1 << s, kernel: whole.map(&:to_i)) if whole.all? { |v| v == v.round }
        end
        raise Error, "filter2D: only weights that are whole numbers of 1/65536"
      end

      def getStructuringElement(shape, ksize, _anchor = [-1, -1])
        want(shape == MORPH_RECT, "getStructuringElement: only MORPH_RECT")
        Array.new(ksize[1]) { Array.new(ksize[0], 1) }
      end

      def window(kernel, iterations, what)
        kernel ||= Array.new(3) { Array.new(3, 1) }
        k = kernel.to_a
        want(k.all?(Array) && k.map(&:size).uniq.size == 1 && k.flatten.none?(0), "#{what}: only a full rectangle as the kernel")
        want(iterations >= 1, "#{what}: at least one iteration")
        (odd_square([k[0].size, k.size], what) - 1) * iterations.to_i + 1 # n times a box is a larger box
      end

      def morph(src, name, kernel, iterations, borderType)
        want(borderType == BORDER_CONSTANT, "#{name}: only the default border")
        n = window(kernel, iterations, name)
        n == 1 ? src : src.node(name, ksize: n)
      end

      def erode(src, kernel, anchor = [-1, -1], times = 1, borderType = BORDER_CONSTANT, iterations: times)
        want(anchor.to_a == [-1, -1], "erode: only the anchor in the middle")
        morph(src, "Erode", kernel, iterations, borderType)
      end

      def dilate(src, kernel, anchor = [-1, -1], times = 1, borderType = BORDER_CONSTANT, iterations: times)
        want(anchor.to_a == [-1, -1], "dilate: only the anchor in the middle")
        morph(src, "Dilate", kernel, iterations, borderType)
      end

      def morphologyEx(src, op, kernel, times = 1, iterations: times)
        e = ->(x) { erode(x, kernel, iterations: iterations) }
        d = ->(x) { dilate(x, kernel, iterations: iterations) }
        want((0..6).cover?(op), "morphologyEx: the operation")
        case op
        when MORPH_ERODE then e.(src)
        when MORPH_DILATE then d.(src)
        when MORPH_OPEN then d.(e.(src))
        when MORPH_CLOSE then e.(d.(src))
        when MORPH_GRADIENT then subtract(d.(src), e.(src))
        when MORPH_TOPHAT then subtract(src, d.(e.(src)))
        else subtract(e.(d.(src)), src)
        end
      end

      # --- Colours and sizes

      def split(src) = src.names.map { |n| Image.new(src.graph, n, src.size) }

      def merge(mv)
        want(mv.size == 3 && mv.all? { |v| v.is_a?(Image) && v.names.size == 1 }, "merge: three images of one channel")
        want(mv.map(&:size).uniq.size == 1 && mv.all? { |v| v.graph.equal?(mv[0].graph) }, "merge: images of one size")
        Image.new(mv[0].graph, mv.map { |v| v.names[0] }, mv[0].size)
      end

      def cvtColor(src, code)
        name = COLOURS.key(code)
        want(name && !name.empty?, "cvtColor: only #{COLOURS.keys.map { |k| "COLOR_#{k}" }.join(', ')}")
        want(src.names.size == (name == "GRAY2BGR" ? 1 : 3), "cvtColor: COLOR_#{name} of #{src.names.size} channels")
        return Image.new(src.graph, name == "GRAY2BGR" ? src.names * 3 : src.names.reverse, src.size) if %w[GRAY2BGR BGR2RGB].include?(name)

        src.whole("CvtColor", name.end_with?("GRAY") ? 1 : 3, code: name)
      end

      def inRange(src, lowerb, upperb)
        n = src.names.size
        bound = lambda do |b|
          b = Array(b)
          want(b.size == n && b.all? { |v| v == v.to_i }, "inRange: #{n} whole numbers for each bound")
          b.map(&:to_i)
        end
        src.whole("InRange", 1, lowerb: bound.(lowerb), upperb: bound.(upperb))
      end

      def resize(src, dsize, fx = 0, fy = 0, kind = INTER_LINEAR, interpolation: kind)
        want((0...INTERPOLATIONS.size).cover?(interpolation), "resize: the interpolation")
        if dsize.nil?
          want(fx > 0 && fy > 0, "resize: a size, or factors")
          dsize = [(src.size[1] * fx).round(half: :even), (src.size[0] * fy).round(half: :even)]
          want(dsize[0].to_f / src.size[1] == fx && dsize[1].to_f / src.size[0] == fy,
               "resize: only factors that give whole sizes; give the size instead")
        else
          want(fx == 0 && fy == 0, "resize: a size, or factors")
        end
        w, h = dsize.map(&:to_i)
        src.node("Resize", [h, w], width: w, height: h, interpolation: INTERPOLATIONS[interpolation])
      end

      # --- Two images, or an image and a number

      # of: the function of two numbers, for a table; nodes: the operators for two images.
      def two(a, b, of, nodes)
        unless a.is_a?(Image) && b.is_a?(Image)
          img, k, left = a.is_a?(Image) ? [a, b, true] : [b, a, false]
          want(img.is_a?(Image) && k.is_a?(Integer), "two images, or one and a whole number")
          want(img.names.size == 1, "a number with an image of three channels: cv2 takes it for the first channel only")
          return img.lut((0...256).map { |v| (left ? of.(v, k) : of.(k, v)).clamp(0, 255) })
        end
        want(a.shape == b.shape, "images of #{a.shape} and #{b.shape}")
        want(a.graph.equal?(b.graph), "images of two functions")
        Image.new(a.graph, a.names.zip(b.names).map { |x, y| nodes.(a.graph, x, y) }, a.size)
      end

      def wide(op, cut)
        lambda do |g, a, b|
          a, b = [a, b].map { |v| g.op("Cast", v, to: Onnx::INT32) }
          s = g.op(op, a, b)
          s = g.op(*cut.(g, s)) if cut
          g.op("Cast", s, to: Onnx::UINT8)
        end
      end

      def add(a, b) = two(a, b, ->(x, y) { x + y }, wide("Add", ->(g, s) { ["Min", s, g.number(255)] }))
      def subtract(a, b) = two(a, b, ->(x, y) { x - y }, wide("Sub", ->(g, s) { ["Max", s, g.number(0)] }))

      def absdiff(a, b)
        two(a, b, ->(x, y) { (x - y).abs }, ->(g, x, y) { wide("Sub", nil).(g, g.op("Max", x, y), g.op("Min", x, y)) })
      end

      def max(a, b) = two(a, b, ->(x, y) { [x, y].max }, ->(g, x, y) { g.op("Max", x, y) })
      def min(a, b) = two(a, b, ->(x, y) { [x, y].min }, ->(g, x, y) { g.op("Min", x, y) })

      def bits(name, a, b, of)
        [a, b].each { |k| want(k.is_a?(Image) || k.between?(0, 255), "a number of 8 bits") }
        two(a, b, of, ->(g, x, y) { g.op(name, x, y) })
      end

      def bitwise_and(a, b) = bits("BitwiseAnd", a, b, ->(x, y) { x & y })
      def bitwise_or(a, b) = bits("BitwiseOr", a, b, ->(x, y) { x | y })
      def bitwise_xor(a, b) = bits("BitwiseXor", a, b, ->(x, y) { x ^ y })

      # --- Models

      # The bytes of the model of a function of images of these shapes, [rows, columns] or [rows, columns, 3] each. Its inputs
      # are x (or x0, x1, ...) and its outputs y (or y0, ..., when it answers an Array).
      def trace(function, *shapes, custom: false, name: "f")
        g = Graph.new
        names = shapes.size == 1 ? ["x"] : shapes.each_index.map { |i| "x#{i}" }
        images = names.zip(shapes).map do |n, s|
          want(s.size == 2 || (s.size == 3 && s[2] == 3 && s[0] > 1), "an image of the shape #{s}")
          planes = s.size == 2 ? [n] : (0...3).map { |c| "#{n}_#{c}" }
          if s.size == 3
            g.nodes << Onnx.node("Transpose", [n], ["#{n}_planes"], perm: [0, 3, 1, 2])
            g.nodes << Onnx.node("Split", ["#{n}_planes"], planes, axis: 1, num_outputs: 3)
          end
          Image.new(g, planes, s)
        end
        got = function.call(*images)
        got = [got] unless got.is_a?(Array)
        want(!got.empty? && got.all? { |v| v.is_a?(Image) && v.graph.equal?(g) }, "the function answers no image")
        want(got.all? { |v| v.names.size == 1 || v.size[0] > 1 }, "a colour image of one row, which a model could not tell from a grey one")
        outs = got.size == 1 ? ["y"] : got.each_index.map { |i| "y#{i}" }
        made = g.nodes.flat_map(&:outputs).to_h { |o| [o, true] }
        taken = {}
        got.zip(outs) do |v, y|
          if v.names.size == 3
            g.nodes << Onnx.node("Concat", v.names, ["#{y}_planes"], axis: 1)
            g.nodes << Onnx.node("Transpose", ["#{y}_planes"], [y], perm: [0, 2, 3, 1])
          elsif made[v.names[0]] && !taken.key?(v.names[0])
            taken[v.names[0]] = y
          else # an input, or an image that is answered twice
            g.nodes << Onnx.node("Identity", v.names, [y])
          end
        end
        g.nodes.each do |n|
          n.inputs.map! { |i| taken.fetch(i, i) }
          n.outputs.map! { |o| taken.fetch(o, o) }
        end
        needed = outs.to_h { |o| [o, true] } # what the function did not use is left out
        nodes = g.nodes.reverse.select do |n|
          next false unless n.outputs.any? { |o| needed[o] }

          n.inputs.each { |i| needed[i] = true }
        end
        value = lambda do |n, shape|
          Onnx.value(n, Onnx::UINT8, shape.size == 2 ? [1, 1, *shape] : [1, *shape])
        end
        graph = Onnx.graph(nodes.reverse, name, names.zip(shapes).map { |n, s| value.(n, s) },
                           got.zip(outs).map { |v, y| value.(y, v.shape) }, g.inits.select { |k, _| needed[k] }.values)
        bytes = Onnx.serialize(Onnx.model(graph, Nodes.imports, 8))
        custom ? Define.define(bytes) : Define.lower(bytes)
      end

      # The function on images, compiled for each new size: run.(pixels, shape, pixels, shape, ...) -> the results' Strings
      def jit(function, threads = nil)
        done = {}
        lambda do |*images|
          strings, shapes = images.each_slice(2).to_a.transpose
          kernel = done[shapes] ||= Host.load(Define.parsed(trace(function, *shapes)), threads)
          kernel.run(*strings)
        end
      end
    end
  end
end
