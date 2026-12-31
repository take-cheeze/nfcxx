# frozen_string_literal: true
# What the filters so far make of a frame: Frame, Window and the pixel formats of scripts/vision_ffmpeg.py in Ruby.
require "set"
require_relative "nodes"
require_relative "text"

module UopGen
  module Vision
    module FFmpeg
      # name: [the planes' log2 shrink of width and height, component of each plane in `lut`, limited range]
      FORMATS = {
        "gray" => [[[0, 0]], "c", false], "gbrp" => [[[0, 0]] * 3, "gbr", false],
        "yuv420p" => [[[0, 0], [1, 1], [1, 1]], "yuv", true], "yuv422p" => [[[0, 0], [1, 0], [1, 0]], "yuv", true],
        "yuv444p" => [[[0, 0]] * 3, "yuv", true], "yuv440p" => [[[0, 0], [0, 1], [0, 1]], "yuv", true],
        "rgb24" => [[[0, 0]] * 3, "rgb", false], "bgr24" => [[[0, 0]] * 3, "bgr", false]
      }
      # the components of the formats with alpha (a), or a byte that says nothing (x)
      RGBA = { "rgba" => "rgba", "bgra" => "bgra", "argb" => "argb", "abgr" => "abgr", "bgr0" => "bgrx", "gbrap" => "gbra" }.freeze
      RGBA.each { |name, comps| FORMATS[name] = [[[0, 0]] * 4, comps, false] }
      [420, 422, 444].each { |n| FORMATS["yuva#{n}p"] = [[*FORMATS["yuv#{n}p"][0], [0, 0]], "yuva", true] }
      FLOAT_FORMATS = ["gbrpf32le"].freeze
      FORMATS["gbrpf32le"] = [[[0, 0]] * 3, "gbr", false]
      RGB = FORMATS.keys.select { |f| FORMATS[f][1].include?("r") }.freeze
      PACKED = (RGB - ["gbrp", "gbrap", *FLOAT_FORMATS]).freeze
      FORMATS["gray16le"] = [[[0, 0]], "w", false]
      FORMATS["gray8"] = FORMATS["gray"]
      FORMATS.freeze
      ALIAS = { "gray8" => "gray", "gray16" => "gray16le" }.freeze
      NUMBER = "n" # the model's input that has the number of a frame
      STATE = "s" # s0, s1, ...: inputs that have what a run on the frame before made as s0_new, ...
      # what probe() says of the source of 6.1.1: [border, rdiv read, ...]. probe() itself is not ported
      STOCK = ["ffmpeg", false, false, false, false, false].freeze

      # Of which frames of the video the results are, for an input of n frames that are numbered from 0 (see vision_ffmpeg.Window)
      Window = Struct.new(:first, :step, :after, :late, :full, :least, :end_, keyword_init: true) do
        def initialize(first: 0, step: 1, after: 0, late: 0, full: false, least: 1, end_: 1) = super
      end

      class Counter
        def initialize = (@n = 0)
        def next = (@n += 1)
      end

      def self.names(v, n) = n == 1 ? [v] : (0...n).map { |p| "#{v}#{p}" }

      def self.table(values) = "table #{values.join(' ')}"

      def self.integer(d, what)
        raise Error, "#{what} is #{d}" unless d.to_f.finite? && d.abs < 2**31

        d
      end

      class Frame
        attr_accessor :fmt, :w, :h, :sub, :comps, :limited, :lines, :names, :window, :around, :several, :view, :timed, :field, :edge,
                      :edges, :square, :states, :reports, :sources, :syncs, :inputs, :timing, :drawn, :nodes, :count, :full, :matrix,
                      :like
        attr_reader :first

        def initialize(fmt, w, h, full = nil, matrix = nil, like = STOCK, field = nil, edge = [])
          @first = [fmt, w, h]
          @window, @around, @several, @view = Window.new, false, false, []
          @timed = false # made by a filter over time
          @field, @edge, @edges, @square = field, edge.to_set, Set.new, true
          @states = [] # their sizes; one list for all frames of a graph, like nodes
          @reports = [] # what the measuring filters print of them
          @sources, @syncs, @inputs = Set[0], [], [["x", @first]]
          @timing = nil # [ticks of the time base per frame, ticks per second]
          @drawn = []
          @nodes, @count, @full, @matrix, @like = [], Counter.new, full, matrix, like
          be(fmt, w, h)
          @names = FFmpeg.names("x", @sub.size)
        end

        def be(fmt, w, h)
          @fmt, @w, @h = ALIAS.fetch(fmt, fmt), w, h
          @sub, @comps, @limited = FORMATS.fetch(@fmt)
          @lines = @sub.map { [] }
        end

        def size(p)
          sw, sh = sub[p]
          [-(-h >> sh), -(-w >> sw) * (fmt == "gray16le" ? 2 : 1)]
        end

        # The shape of a frame as an array, for a packed format; else one for each plane.
        def shape = PACKED.include?(fmt) ? [[h, w, sub.size]] : (0...sub.size).map { |p| size(p) }

        def all(*more) = lines.each { |own| own.concat(more) }

        def name! = "t#{count.next}"

        # One more frame that is this one now.
        def fork
          flush
          f = dup
          f.names = names.dup
          f.lines = sub.map { [] }
          f
        end

        # One more frame: this one, made of the frames that come k later in the video.
        def at(k)
          flush
          made = {}
          nodes.each { |n| n.outputs.each { |o| made[o] = n } }
          renamed = lambda do |name|
            base, t = name.split("@", 2)
            "#{base}@#{t.to_i + k}".delete_suffix("@0")
          end
          later = lambda do |name|
            new = renamed.(name)
            if made.key?(name) && !made.key?(new)
              n = made[name]
              m = OnnxModel::Node.new(n.op_type, n.domain, n.name, n.inputs.map { |i| later.(i) }, n.outputs.map { |o| renamed.(o) },
                                      n.attrs.dup)
              nodes << m
              m.outputs.each { |o| made[o] = m }
            end
            new
          end
          f = fork
          if k != 0
            f.names = names.map { |n| later.(n) }
            f.around = true
          end
          f
        end

        # The frames that come this much later, for a filter over time (see vision_ffmpeg.Frame.times).
        def times(offsets, repeat: true, **more)
          v = window
          raise Error, "behind a filter that goes from frame to frame" unless states.empty?
          if v.step != 1 || v.full || !edges.empty? || several || (repeat && (around || v != Window.new))
            raise Error, "behind another filter over time"
          end

          v = Window.new(first: v.first + more.fetch(:first, 0), after: v.after + more.fetch(:after, 0),
                         late: v.late + more.fetch(:late, 0), step: more.fetch(:step, 1), full: more.fetch(:full, false),
                         least: [v.least, more.fetch(:least, 1)].max, end_: [v.end_, more.fetch(:end, 1)].max)
          offsets.map { |k| at(k) }.each do |f|
            f.window = v
            f.timed = true
          end
        end

        # The video that the filters behind see is this one with its frames taken out, again or in another order.
        # keeping: the names of the filters that keep frames by what is in them (vision_filters_content, not ported)
        def reorder(*op, keeping: [])
          raise Error, "behind another filter over time" if timed || several
          raise Error, "behind a filter that goes from frame to frame" unless states.empty?
          raise Error, "behind fps" if view.any? { |v| v.start_with?("fps:") }
          raise Error, "behind decimate, which changes the rate" if view.any? { |v| v.start_with?("decimate:") }
          if view.any? { |v| keeping.include?(v.split(":")[0]) } && op != ["setpts", "count"]
            raise Error, "behind a filter that keeps frames by what is in them: only setpts=N/FRAME_RATE/TB"
          end
          raise Error, "behind a filter that counts the frames" if numbered?

          @view = [*view, op.join(":")]
        end

        # The name of an input that has the number of the frame, as four bytes, the least first.
        def number
          raise Error, "behind another filter over time" if timed || several

          NUMBER
        end

        # [name of an input, name of the output that is its value for the next frame]
        def state(size)
          raise Error, "behind a filter that does not make one frame after the other" if several || window.step != 1 || window.full

          name = "#{STATE}#{states.size}"
          states << size.to_a
          [name, "#{name}_new"]
        end

        # Whether the planes are made of the number of their frame.
        def numbered?
          flush
          need = names.to_set
          nodes.reverse_each { |n| need.merge(n.inputs) if n.outputs.any? { |o| need.include?(o) } }
          need.any? { |i| i.split("@", 2)[0] == NUMBER }
        end

        # The field that comes first if the frame is marked as interlaced, else nil.
        def interlaced
          if field == "?"
            raise Error, "the frames are marked as interlaced, each for itself: say which field is first, if the filter has an option for that"
          end

          field
        end

        # An operator that works on planes on some planes, with the same planes of `others`, that makes the planes `out`.
        def on(planes, name, others: [], out: nil, **attrs)
          [self, *others].each(&:flush)
          outs = (out || planes).map { name! }
          node!(name, planes.flat_map { |p| [self, *others].map { |f| f.names[p] } }, outs, **attrs)
          (out || planes).zip(outs) { |p, n| names[p] = n }
        end

        def node!(name, inp, out, **attrs) = nodes << Nodes.custom_node(FF, name, inp, out, **attrs)

        # The planes' lines as nodes.
        def flush
          lines.each_with_index do |own, p|
            own.each do |line|
              out = name!
              node = Nodes.node_of(line, names[p], out)
              node = Nodes.custom_node(FF, "lut", names[p], out, table: node.attrs["table"]) if node.op_type == "LUT"
              nodes << node
              names[p] = out
            end
          end
          @lines = sub.map { [] }
        end

        # `scale`, a `format` that converts: swscale (vision_swscale.py, vision_ffmpeg._scale) is not ported
        def scale(to, width, height, _flags = "", **more)
          return if [to, width, height] == [fmt, w, h] && !more[:out_matrix] && more[:in_range] == more[:out_range]

          raise Error, "scale: #{fmt} #{w}x#{h} to #{to} #{width}x#{height} is not ported to Ruby"
        end
      end
    end
  end
end
