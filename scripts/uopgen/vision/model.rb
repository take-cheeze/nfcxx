# frozen_string_literal: true
# The frames of a graph as a model: to_model and frame_model of scripts/vision_ffmpeg.py in Ruby .
require_relative "graph"
require_relative "reports"
require_relative "define"

module UopGen
  module Vision
    module FFmpeg
      module_function

      def later(name, k) = k == 0 ? name : "#{name}@#{k}"

      # The model of a command's filters. size: [W, H], if the command does not say. edge: see Frame.
      def to_model(command, size: nil, custom: false, like: STOCK, edge: [], timing: nil)
        c = parse_command(command)
        raise Error, "more than one input: scripts/vision_run.py runs those" if c[:inputs] > 1
        raise Error, "the command's size is #{c[:size][0]}x#{c[:size][1]}" if size && c[:size] && size != c[:size]

        w, h = c[:size] || size || [nil, nil]
        frame_model(filters(c[:graph], w, h, c[:pix_fmt], like: like, after: c[:after], flags: c[:flags], edge: edge, timing: timing), custom: custom)
      end

      def planes_of(f, v, times)
        if PACKED.include?(f.fmt)
          return times.map { |k| Onnx.value(later(v, k), Onnx::UINT8, [1, f.h, f.w, f.sub.size]) }
        end

        elem = FLOAT_FORMATS.include?(f.fmt) ? Onnx::FLOAT : Onnx::UINT8
        times.flat_map { |k| FFmpeg.names(v, f.sub.size).each_with_index.map { |n, p| Onnx.value(later(n, k), elem, [1, 1, *f.size(p)]) } }
      end

      def image(name, size) = Onnx.value(name, Onnx::UINT8, [1, 1, *size])

      # The model that makes a Frame, or the frames of a list: a Onnx::Model without custom nodes, or with custom: the bytes of
      # one that keeps them and has their definitions.
      def frame_model(frames, custom: false)
        frames = frames.is_a?(Array) ? frames : [frames]
        frame = frames[0]
        videos = frame.inputs.map { |v, made| [v, Frame.new(*made)] } # the prefix of the planes of each, and a frame of its kind
        first = videos.empty? ? frame : videos[0][1]
        frames.each do |f|
          f.flush
          unless [f.fmt, f.w, f.h, f.full, f.matrix] == [frame.fmt, frame.w, frame.h, frame.full, frame.matrix]
            raise Error, "frames of different kinds one after the other"
          end
        end

        names = frames.flat_map(&:names)
        nodes = frame.nodes.dup
        outs = (0...frames.size).flat_map { |k| FFmpeg.names("y", frame.sub.size).map { |n| later(n, k) } }
        made = nodes.flat_map(&:outputs).to_set
        new = {}
        states = (0...frame.states.size).map { |i| "#{STATE}#{i}" }
        need = names.to_set | states.map { |s| "#{s}_new" }
        live = []
        nodes.reverse_each do |n| # what a plane that is not used was made by
          next unless n.outputs.any? { |o| need.include?(o) }

          live << n
          need.merge(n.inputs)
        end
        nodes = live.reverse
        free = (need - made).map { |n| n.split("@", 2) }
        counted = free.select { |b, _| b == NUMBER }.map { |_, t| t.to_i }.uniq.sort
        times = free.reject { |b, t| b == NUMBER || states.include?(t ? "#{b}@#{t}" : b) }.map { |_, t| t.to_i }.uniq.sort
        times = [0] if times.empty?
        names.zip(outs) do |name, out|
          if made.include?(name) && !new.key?(name)
            new[name] = out
          else
            nodes << Onnx.node("Identity", [name], [out])
          end
        end
        nodes.each do |n|
          n.inputs.map! { |i| new.fetch(i, i) }
          n.outputs.map! { |o| new.fetch(o, o) }
        end
        fed = videos + frame.drawn.map { |v, m, _| [v, Frame.new(*m)] } # the inputs that are pictures
        fed.reverse_each do |v, f|
          next unless PACKED.include?(f.fmt) # [1, H, W, C] -> C planes

          c = f.sub.size
          nodes = times.flat_map do |k|
            [Onnx.node("Transpose", [later(v, k)], [later("#{v}_planes", k)], perm: [0, 3, 1, 2]),
             Onnx.node("Split", [later("#{v}_planes", k)], FFmpeg.names(v, c).map { |n| later(n, k) }, axis: 1, num_outputs: c)]
          end + nodes
        end
        if PACKED.include?(frame.fmt)
          c = frame.sub.size
          (0...frames.size).each do |k|
            nodes << Onnx.node("Concat", outs[c * k, c], [later("y_planes", k)], axis: 1)
            nodes << Onnx.node("Transpose", [later("y_planes", k)], [later("y", k)], perm: [0, 2, 3, 1])
          end
        end
        numbers = counted.map { |k| image(later(NUMBER, k), [1, 4]) }
        kept_in = states.zip(frame.states).map { |s, size| image(s, size) }
        kept_out = states.zip(frame.states).map { |s, size| image("#{s}_new", size) }
        images = fed.flat_map { |v, f| planes_of(f, v, times) }
        graph = Onnx.graph(nodes, "ffmpeg", images + numbers + kept_in, planes_of(frame, "y", (0...frames.size).to_a) + kept_out)
        model = Onnx.model(graph, Nodes.imports, 8)
        Nodes.lower(model) unless custom
        props(model, frames, frame, first, videos, times, counted, states)
        custom ? Define.define(Onnx.serialize(model)) : model
      end

      # For who runs it on frames that say what they are (tools/vision-gst)
      def props(model, frames, frame, first, videos, times, counted, states)
        # the matrix is that of ISO/IEC 23091-2, or -1 like the range
        matrix = { nil => -1, "bt709" => 1, "fcc" => 4, "bt601" => 6, "smpte240m" => 7, "bt2020" => 9 }.fetch(frame.matrix)
        full = frame.full.nil? ? -1 : (frame.full ? 1 : 0)
        model.meta["video"] = "#{first.fmt} #{first.w}x#{first.h} #{frame.fmt} #{frame.w}x#{frame.h} #{full} #{matrix}"
        w = frame.window
        if times != [0] || frames.size > 1 || w != Window.new || !frame.view.empty? || !counted.empty? || !states.empty? || !frame.syncs.empty?
          after = frames.map { |f| f.window.after }.join(",")
          text = "frames=#{times.join(',')} first=#{w.first} step=#{w.step} after=#{after} late=#{w.late} full=#{w.full ? 1 : 0} " \
                 "least=#{w.least} end=#{w.end_}"
          text += " edges=#{frame.edges.to_a.sort.join(',')}" unless frame.edges.empty?
          text += " view=#{frame.view.join(';')}" unless frame.view.empty?
          text += " numbered=#{counted.join(',')}" unless counted.empty?
          text += " state=#{states.size}" unless states.empty?
          text += " sync=#{frame.syncs[0].join(':')}" if videos.size > 1
          model.meta["window"] = text
        end
        unless frame.drawn.empty? # as json.dumps writes it
          said = ->(v) { v.is_a?(Array) ? "[#{v.map { |x| said.(x) }.join(', ')}]" : JSON.generate(v, ascii_only: true) }
          model.meta["drawn"] = said.(frame.drawn.map { |_, _, d| d })
        end
        model.meta["report"] = Reports.json(frame.reports) unless frame.reports.empty?
      end
    end
  end
end
