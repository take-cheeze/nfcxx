# frozen_string_literal: true
# The registry of filters, the command line and the building of a filter graph.
require "json"
require "shellwords"
require_relative "frame"

module UopGen
  module Vision
    module FFmpeg
      T = Text

      # A list of frames that a filter makes one after the other, not for outputs of its own.
      class Results < Array; end

      # name => [pixel formats or nil for all, options' order, ->(frames, options) { frame or frames }]
      FILTERS = {}
      # name => ->(frame, arguments as text, like) {}: the filters which parse their own options
      BASIC = {}

      module_function

      def filter(name, formats, order, &run) = FILTERS[name] = [formats, order, run]

      def basic(name, &run) = BASIC[name] = run

      # For a filter with one input: the frame that is changed is the result.
      def one(&f)
        ->(fs, o) { f.call(fs[0], o) || fs[0] }
      end

      def grid(text)
        m = /\A(\d+)x(\d+)\z/.match(text)
        raise Error, "the grid #{text}" unless m

        [m[1].to_i, m[2].to_i]
      end

      TWO = %w[xfade blend lut2 overlay maskedthreshold].freeze
      INPUTS = { "maskedmin" => 3, "maskedmax" => 3, "maskedmerge" => 3, "threshold" => 4, "maskedclamp" => 3, "framepack" => 2,
                 "freezeframes" => 2, "alphamerge" => 2, "premultiply" => 2, "unpremultiply" => 2, "displace" => 3, "remap" => 3,
                 "haldclut" => 2, "hysteresis" => 2, "morpho" => 2, "varblur" => 2, "midequalizer" => 2, "multiply" => 2, "psnr" => 2,
                 "identity" => 2, "msad" => 2, "ssim" => 2, "corr" => 2, "vif" => 2, "convolve" => 2, "xcorrelate" => 2 }
               .merge(TWO.to_h { |n| [n, 2] }).freeze

      def source?(name) = Sources::SOURCES.key?(name) || Moving::MOVING.key?(name)

      # How many inputs and outputs a filter has.
      def pads(name, args)
        return [0, 1] if source?(name)
        return [1, 0] if name == "nullsink"

        order = ->(fallback) { FILTERS[name]&.fetch(1) || fallback }
        case name
        when "split", "hstack", "vstack", "xstack", "xmedian", "mix"
          o = T.options(name, args, name == "split" ? ["outputs"] : order.(%w[inputs]))
          n = T.number(o.fetch("outputs", o.fetch("inputs", name == "xmedian" ? "3" : "2"))).to_i
          n = grid(o["grid"]).inject(:*) if o.key?("grid")
          name == "split" ? [1, n] : [n, 1]
        when "concat"
          o = T.options(name, args, %w[n v a unsafe])
          raise Error, "concat: of one video and no sound" unless o.fetch("v", "1") == "1" && o.fetch("a", "0") == "0"

          [T.number(o.fetch("n", "2")).to_i, 1]
        when "interleave" then [T.number(T.options(name, args, ["nb_inputs/n"]).fetch("nb_inputs", "2")).to_i, 1]
        when "streamselect"
          o = T.options(name, args, %w[inputs map])
          [T.number(o.fetch("inputs", "2")).to_i, o.fetch("map", "").split.size]
        when "extractplanes" then [1, T.options(name, args, ["planes"]).fetch("planes", "r").split("+").size]
        when "limitdiff" then [2 + (T.switch(T.options(name, args, order.([])).fetch("reference", "0")) ? 1 : 0), 1]
        when "guided" then [1 + (%w[on 1].include?(T.options(name, args, order.([])).fetch("guidance", "off")) ? 1 : 0), 1]
        when "scale2ref" then [2, 2]
        when "mergeplanes" then [Last.mapping(T.options(name, args, order.([]))).map(&:first).max + 1, 1]
        else [INPUTS.fetch(name, 1), 1]
        end
      end

      # The pixel format that a `format` leaves frames of the format `now` in.
      def format(name, args, now)
        o = T.options(name, args, ["pix_fmts"])
        fmts = o.fetch("pix_fmts", "").split("|", -1).map { |v| ALIAS.fetch(v, v) }
        fmts = [""] if fmts.empty?
        return now if name == "noformat" && now && !fmts.include?(now)
        if name == "noformat" || (!fmts.include?(now) && fmts.size != 1)
          raise Error, "#{name}=#{args} chooses what to convert #{now || 'the frames'} to"
        end

        fmt = fmts.include?(now) ? now : fmts[0]
        raise Error, "the pixel format #{fmt} is not supported (there are #{FORMATS.keys.join(', ')})" unless FORMATS.key?(fmt)

        fmt
      end

      def known
        [*BASIC.keys, *FILTERS.keys, *FLOAT_FILTERS.keys, *Sources::SOURCES.keys, *Moving::MOVING.keys, "format", "noformat",
         "scale", "scale2ref", "nullsink"]
      end

      # The names of the planes of the second, third and fourth input
      PREFIX = "uvw"
      # Filters of several videos, and which frames go together (framesync.c)
      SYNC = %w[overlay blend hstack vstack xstack xmedian mix lut2 maskedmin maskedmax maskedmerge maskedclamp maskedthreshold limitdiff
                alphamerge midequalizer haldclut hysteresis morpho varblur multiply psnr identity msad ssim corr]
             .to_h { |n| [n, "longest"] }
             .merge("mergeplanes" => "shortest", "vif" => "shortest", "threshold" => "shortest", "displace" => "first",
                    "premultiply" => "main", "unpremultiply" => "main", "remap" => "first", "streamselect" => "shortest").freeze
      OWN_SYNC = %w[xfade concat freezeframes scale2ref].freeze

      # For a filter whose inputs are different videos: [which frames go together, its arguments without that].
      def across(name, args)
        return [nil, args] if OWN_SYNC.include?(name)
        raise Error, "#{name}: of two videos" unless SYNC.key?(name)
        raise Error, "vif: has no options" if name == "vif" && !args.empty?

        rule = SYNC[name]
        kept = []
        (args.empty? ? [] : args.split(":", -1)).each do |part|
          key, _, value = part.partition("=").map(&:strip)
          if key == "shortest" && %w[1 true 0 false].include?(value)
            rule = "shortest" if %w[1 true].include?(value)
          elsif key == "eof_action" && %w[repeat 0 endall 1].include?(value)
            rule = "shortest" if %w[endall 1].include?(value)
          elsif key == "repeatlast" && %w[1 true].include?(value)
            next
          elsif key == "duration" && name == "mix" && %w[longest 0 shortest 1 first 2].include?(value)
            rule = { "0" => "longest", "1" => "shortest", "2" => "first" }.fetch(value, value)
          elsif %w[shortest eof_action repeatlast ts_sync_mode].include?(key)
            raise Error, "#{name}: #{part} with two videos"
          else
            kept << part
          end
        end
        [rule, kept.join(":")]
      end

      # A filter graph's text -> the Frame it answers, or if it makes several of one, an Array of them. after: more filters
      # [name, arguments]; others: for the second input and those behind it, {w:, h:, fmt:, full:, matrix:, field:} or nil.
      def filters(text, w = nil, h = nil, fmt = nil, like: STOCK, after: [], flags: "", full: nil, matrix: nil, field: nil, edge: [],
                  timing: nil, others: [])
        steps, last = text && !text.strip.empty? ? T.link(text, method(:pads)) : [[], nil]
        after.each_with_index do |(name, args), i|
          steps << [name, args, [last], [["after", i]]]
          last = ["after", i]
        end
        frames = {}
        second = ->(k) { k.nil? || k.to_s.start_with?("#") }
        video = steps.any? { |s| s[2].any? { |k| second.(k) } }
        base = nil # what the frames of the sources share with those of the videos
        if steps.any? { |s| source?(s[0]) }
          if video
            generated = Set[]
            steps.each do |name, args, ins, outs|
              if source?(name) || !ins.empty? && ins.all? { |k| generated.include?(k) }
                generated.merge(outs)
              elsif fmt.nil? && %w[format noformat].include?(name) && steps.count { |s| s[2].include?(nil) } == 1
                fmt = format(name, args, nil)
              end
            end
            frames.merge!(inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing))
            base = frames[nil][0]
          else
            base = Frame.new("gray", 1, 1, nil, nil, like)
            base.inputs = []
            base.timing = timing
          end
        end
        steps.each_with_index do |(name, args, ins, outs), i|
          fmt = format(name, args, nil) if fmt.nil? && %w[format noformat].include?(name) && steps.count { |s| s[2].include?(nil) } == 1
          if !frames.key?(nil) && ins.any? { |k| second.(k) }
            frames.merge!(inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing))
          end
          raise Error, "the filter #{name} is not supported (there are #{known.sort.join(', ')})" unless known.include?(name)

          if source?(name)
            frames[outs[0]] = Results[source(name, args, steps[(i + 1)..], outs[0], base, video)]
            next
          end

          got = ins.map { |k| second.(k) ? Results[*frames.fetch(k).map(&:fork)] : frames.delete(k) }
          next if name == "nullsink" # what goes in is dropped
          rule = nil
          sources = got.flat_map { |g| g.map(&:sources) }.inject(Set.new, :|)
          kinds = got.flat_map { |g| g.map(&:sources) }.uniq
          if kinds.size > 1 && kinds.include?(Set[])
            args = with_source(name, args, got)
          elsif kinds.size > 1
            rule, args = across(name, args)
          end
          if got.map { |g| g.map { |f| [f.window, f.view] } }.uniq.size > 1
            raise Error, "#{name}: its inputs have frames at different times"
          end

          made = got[0].zip(*got[1..]).map { |mine| run(name, args, mine, steps[(i + 1)..], outs, like, flags) }
          made.each { |m| m.each_with_index { |f, j| f.sources = name == "scale2ref" ? got[j][0].sources : sources } }
          made[0][0].syncs << [rule] if rule
          if made.any? { |m| m.is_a?(Results) }
            raise Error, "#{name}: behind another filter over time" if made.size > 1

            made[0].each { |f| f.several = true }
            frames[outs[0]] = made[0]
          else
            outs.each_with_index { |o, j| frames[o] = Results[*made.map { |m| m[j] }] }
          end
        end
        got = steps.empty? ? Results[frame(fmt, w, h, full, matrix, like, field, edge, timing: timing)] : frames.fetch(last)
        raise Error, "nullsrc: nothing writes its frames (put geq behind it)" if got.any?(&:junk)
        f = got[0]
        if f.sources.empty? && (got.size > 1 || f.window != Window.new || !f.view.empty? || !f.states.empty? || f.numbered?)
          raise Error, "a filter over time, or one that counts the frames, of a source alone"
        end
        if !f.drawn.empty? && (got.size > 1 || f.inputs.size > 1 || f.window != Window.new || !f.view.empty? || !f.states.empty? ||
                               f.numbered? || f.timed || f.around)
          raise Error, "a source that moves, with a filter over time, one that counts the frames, or a second video"
        end
        together(got) if f.inputs.size > 1
        got.size > 1 ? got : got[0]
      end

      # The frames of the videos that the graph reads, by the name of their link
      def inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing)
        first = frame(fmt, w, h, full, matrix, like, field, edge, timing: timing)
        links = steps.flat_map { |s| s[2] }.select { |k| k.to_s.start_with?("#") }.uniq.sort
        extra = {}
        links.each do |name|
          k = name[1..].to_i
          o = k <= others.size ? others[k - 1] : nil
          raise Error, "the graph reads the video of input #{k}, and there is none" unless o

          f = frame(o[:fmt], o[:w], o[:h], o[:full], o[:matrix], like, o[:field], edge, timing: timing)
          %i[nodes count states edges syncs inputs reports drawn].each { |a| f.public_send("#{a}=", first.public_send(a)) }
          f.names = FFmpeg.names(PREFIX[k - 1], f.sub.size)
          f.sources = Set[k]
          first.inputs << [PREFIX[k - 1], f.first]
          extra[name] = Results[f]
        end
        { nil => Results[first] }.merge(extra)
      end

      # The frame of a source. That of filters/sources has constants for its planes, that of filters/moving inputs of the model,
      # which are drawn for it. video: whether the graph reads one.
      def source(name, args, later, link, base, video)
        moving = Moving::MOVING.key?(name)
        layouts, named = moving ? Moving::MOVING[name][1..] : [Sources::SOURCES[name][1], false]
        behind = later.find { |s| s[2].include?(link) }
        if layouts.size == 1 && !named
          fmt = layouts[0]
        elsif behind && behind[0] == "format"
          fmt = format(behind[0], behind[1], nil)
          raise Error, "#{name} does not draw in #{fmt}" unless layouts.include?(fmt)
        else
          raise Error, layouts.size > 1 ? "#{name}: put format=... right behind it, for it draws in several formats" :
                                          "#{name}: put format=#{layouts[0]} right behind it"
        end
        from = moving ? Moving : Sources
        begin
          planes = nil
          if moving
            (w, h), full, matrix, seconds, _ = from.picture(name, args, fmt, FORMATS.fetch(fmt))
          else
            (w, h), planes, full, matrix, seconds = from.picture(name, args, fmt, FORMATS.fetch(fmt))
          end
          rate = Sources.rate(from.read(name, args))
        rescue Error, RangeLeft, ZeroDivisionError => e
          raise Error, e.message.include?(name) ? e.message : "#{name}=#{args}: #{e.message}"
        end
        if video # the frames go together by their times
          step, second = base.timing || [1, 25]
          raise Error, "#{name}: a rate of #{rate}, which is not that of the video" if rate != Rational(second, step)
          raise Error, "#{name}: a source that ends, next to a video" unless seconds.nil?
        end
        f = Frame.new(fmt, w, h, full, matrix, base.like)
        %i[nodes count states edges syncs inputs timing drawn].each { |a| f.public_send("#{a}=", base.public_send(a)) }
        f.sources = Set[]
        f.junk = name == "nullsrc"
        if moving
          v = "d#{f.drawn.size}_"
          f.names = FFmpeg.names(v, f.sub.size)
          f.drawn << [v, f.first, [name, args, fmt]]
          return f
        end
        f.names = planes.map { f.name! }
        dtype = FLOAT_FORMATS.include?(fmt) ? :float32 : :uint8
        f.names.zip(planes) do |out, plane|
          f.nodes << Onnx.node("Constant", [], [out], value: Onnx.tensor(out, plane.data, dtype, [1, 1, plane.h, plane.w]))
        end
        f
      end

      # For a filter of a source and the video: its arguments without what says when it ends. A source never does, so the
      # filter must end with the video.
      def with_source(name, args, got)
        all = got.flat_map(&:to_a)
        raise Error, "#{name}: of a source and two videos" if all.map(&:sources).reject(&:empty?).uniq.size > 1
        if got.any? { |g| g.size > 1 } || all.any? { |f| f.window != Window.new || !f.view.empty? || f.timed }
          raise Error, "#{name}: of a source and a filter over time"
        end

        rule, args = across(name, args)
        unless rule == "shortest" || rule == "first" && !got[0][0].sources.empty?
          raise Error, "#{name}: its source never ends, say shortest=1"
        end

        args
      end

      # What a graph of several videos may not have
      def together(got)
        f = got[0]
        rules = f.syncs.uniq
        kept = f.reports.sum { |r| defined?(PAIRS) && PAIRS.include?(r["kind"]) ? r["n"] : 0 } # what the measures of pairs keep
        if got.size > 1 || f.window != Window.new || !f.view.empty? || f.states.size != kept || !f.edges.empty? || f.several || f.timed
          raise Error, "a filter over time, and several videos"
        end
        if rules.size != 1 || (!%w[longest shortest first main].include?(f.syncs[0][0]) && f.syncs.size != 1)
          raise Error, "the videos are put together in two ways: #{f.syncs.map { |r| r.join(':') }.sort.join(', ')}"
        end

        f.flush
        if f.nodes.any? { |n| !%w[xfade either].include?(n.op_type) && n.inputs.any? { |i| i.split("@", 2)[0] == NUMBER } }
          raise Error, "a filter that counts the frames, and several videos"
        end
      end

      # What a filter makes of the frames of its inputs: a list with a frame for each output, or Results.
      def run(name, args, mine, steps, outs, like, flags)
        f = mine[0]
        if mine.any?(&:junk)
          reads = /\b(?:p|lum|cb|cr|alpha|r|g|b|(?:p|lum|cb|cr|alpha|r|g|b)sum)\s*\(/
          unless name == "format" && format(name, args, f.fmt) == f.fmt || name == "geq" && !args.match?(reads)
            raise Error, "#{name}: of a nullsrc, whose frames hold memory that was not written (only geq that reads no pixel writes them)"
          end
        end
        raise Error, "#{name} of gray16le frames: they are only the maps of remap" if name != "remap" && mine.any? { |g| g.fmt == "gray16le" }

        begin
          float = mine.any? { |g| FLOAT_FORMATS.include?(g.fmt) }
          if name == "split" && FLOAT_FORMATS.include?(f.fmt)
            f = outs.map { f.fork }
          elsif float && !%w[format noformat scale null copy].include?(name)
            unless FLOAT_FILTERS.key?(name)
              raise Error, "#{name} of float frames is not supported (there are #{FLOAT_FILTERS.keys.sort.join(', ')})"
            end
            raise Error, "multiply: two float videos" if name == "multiply" && mine.any? { |g| g.fmt != f.fmt }

            FLOAT_FILTERS[name].call(f, args, *mine[1..])
          elsif FLOAT_FILTERS.key?(name) && !BASIC.key?(name) && !FILTERS.key?(name)
            raise Error, "#{name} would convert #{f.fmt}"
          elsif %w[format noformat].include?(name)
            f.scale(format(name, args, f.fmt), f.w, f.h, flags)
          elsif name == "scale"
            scale_filter(f, args, flags, wanted(steps, outs[0], f.fmt))
          elsif name == "scale2ref"
            scale_filter(f, args, flags, wanted(steps, outs[0], f.fmt), mine[1])
            f = [f, mine[1]]
          elsif BASIC.key?(name)
            if name == { "yuv" => "lutrgb", "rgb" => "lutyuv" }[RGB.include?(f.fmt) ? "rgb" : "yuv"] || (name == "lutyuv" && f.fmt == "gray")
              raise Error, "#{name} would convert #{f.fmt}"
            end

            BASIC[name].call(f, args, like)
          else
            fmts, order, work = FILTERS.fetch(name)
            mine.each { |g| raise Error, "#{name} would convert #{g.fmt}" unless fmts.include?(g.fmt) }
            f = work.call(mine, T.options(name, args, order))
          end
        rescue Error, RangeLeft, ZeroDivisionError => e
          raise Error, e.message.include?(name) ? e.message : "#{name}=#{args}: #{e.message}"
        end
        made = f.is_a?(Array) ? f : [f]
        made.each { |m| m.junk = false } if name == "geq"
        made
      end

      def frame(fmt, w, h, *marks, timing: nil)
        if fmt.nil?
          raise Error, "the pixel format of the frames is not known: begin the filters with format=..., or give -pix_fmt before -i"
        end
        raise Error, "the pixel format #{fmt} is not supported (there are #{FORMATS.keys.join(', ')})" unless FORMATS.key?(fmt)
        raise Error, "the size of the frames is not known: give --size WxH, or -s before -i" if w.nil? || w == 0

        f = Frame.new(fmt, w, h, *marks)
        f.timing = timing
        f
      end

      # --- The command line.

      # Options that do not change what a frame looks like, up to what the encoder does: without and with a value
      SWITCHES = %w[y n hide_banner nostdin stats nostats an sn dn shortest re noautorotate].freeze
      VALUES = %w[v loglevel c codec c:v codec:v vcodec c:a codec:a acodec b b:v b:a crf q q:v qp preset tune profile:v level g bf
                  threads filter_threads filter_complex_threads f r framerate ss t to frames frames:v vframes loop stream_loop
                  movflags map metadata benchmark_format fps_mode vsync].freeze
      MARKS = %w[color_range colorspace color_primaries color_trc].freeze # of the output: they are written, not applied
      SIZES = { "qcif" => "176x144", "cif" => "352x288", "vga" => "640x480", "svga" => "800x600", "xga" => "1024x768",
                "hd480" => "852x480", "hd720" => "1280x720", "hd1080" => "1920x1080", "uhd2160" => "3840x2160" }.freeze

      def parse_size(text)
        m = /\A(\d+)x(\d+)\z/.match(SIZES.fetch(text, text))
        raise Error, "the size #{text}" unless m && m[1].to_i > 0 && m[2].to_i > 0

        [m[1].to_i, m[2].to_i]
      end

      # An ffmpeg command, as text or as arguments -> {graph:, size:, pix_fmt:, flags:, inputs:, after:}
      def parse_command(command)
        args = command.is_a?(String) ? Shellwords.split(command) : command.to_a
        args = args.drop(1) if !args.empty? && %r{(^|/)ffmpeg[^/]*$}.match?(args[0]) && !args[0].start_with?("-")
        got = { graph: "", size: nil, pix_fmt: nil, flags: "", inputs: 0 }
        before = true
        inp = nil
        outs = 0
        last = args.each_index.select { |i| args[i] == "-i" }.max || 0 # what is before it is for an input
        out_fmt = out_size = simple = nil
        i = 0
        while i < args.size
          a = args[i]
          if !a.start_with?("-") || a == "-"
            outs += 1
            i += 1
            next
          end
          name = a[1..]
          if SWITCHES.include?(name)
            i += 1
            next
          end
          raise Error, "no value for #{a}" if i + 1 >= args.size

          value = args[i + 1]
          i += 2
          before = i - 2 <= last
          if name == "i"
            got[:inputs] += 1
            inp ||= value
          elsif %w[vf filter:v filter:v:0 filter_complex lavfi].include?(name)
            raise Error, "#{a} is not for the output" if before || outs > 0
            raise Error, "filters given twice" unless got[:graph].empty?

            got[:graph] = value
            simple = name.start_with?("vf", "filter:")
          elsif %w[s video_size s:v].include?(name)
            if before
              got[:size] = parse_size(value) if got[:inputs] == 0
            else
              out_size = parse_size(value)
            end
          elsif name == "sws_flags" && !before
            got[:flags] = value
          elsif MARKS.include?(name) && !before
            next
          elsif %w[pix_fmt pixel_format].include?(name)
            if before
              got[:pix_fmt] = ALIAS.fetch(value, value) if got[:inputs] == 0
            else
              out_fmt = ALIAS.fetch(value, value)
            end
          elsif !VALUES.include?(name)
            raise Error, "the option #{a} is not known here, and may change the frames"
          end
        end
        raise Error, "no input (-i)" unless inp
        raise Error, "#{outs} outputs instead of one" unless outs == 1

        m = /(?:^|[=:])(?:s|size)=(\w+)/.match(inp)
        got[:size] = parse_size(m[1]) if got[:size].nil? && m && inp.include?("=") # a source of lavfi
        raise Error, "-sws_flags with -filter_complex" if !got[:flags].empty? && !got[:graph].empty? && !simple

        after = out_size ? [["scale", "#{out_size[0]}:#{out_size[1]}"]] : []
        got.merge(after: after + (out_fmt ? [["format", out_fmt]] : []))
      end
    end
  end
end
