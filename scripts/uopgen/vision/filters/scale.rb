# frozen_string_literal: true
# `scale`, `scale2ref` and a `format` that converts: Frame.scale, Frame._alpha, _scale and _wanted of scripts/vision_ffmpeg.py.
require "set"

module UopGen
  module Vision
    module FFmpeg
      SCALE_OPTIONS = ["w/width", "h/height", "flags", "interl", "size/s", "in_color_matrix", "out_color_matrix", "in_range",
                       "out_range", "force_original_aspect_ratio", "force_divisible_by", "param0", "param1", "eval"].freeze
      RANGES = %w[auto unknown 0].to_h { |k| [k, nil] }.merge(%w[full jpeg pc 2].to_h { |k| [k, 1] },
                                                              %w[limited mpeg tv 1].to_h { |k| [k, 0] }).freeze

      # A plane of a fourth component that says nothing is opaque (also in vision_filters_key)
      Nodes.written("opaque") { |g, planes, _a| [g.flat(planes[0].h, planes[0].w, 255)] }

      class Frame
        # `scale`, a `format` that converts. in_range and out_range: nil, or 1 for full; in_matrix and out_matrix: nil for not given
        def scale(to, width, height, flags = "", **more)
          o = { in_range: nil, out_range: nil, in_matrix: "auto", out_matrix: nil, params: [Float::NAN] * 2 }.merge(more)
          return if [to, width, height] == [fmt, w, h] && o[:out_matrix].nil? && o[:in_range] == o[:out_range]
          if FLOAT_FORMATS.include?(fmt) || FLOAT_FORMATS.include?(to)
            raise Error, "scale: to and from float frames ffmpeg converts through YUV, which is not modelled"
          end
          if fmt == "gray16le" || to == "gray16le"
            raise Error, "scale: gray16le frames are only the maps of remap, in that format from the start"
          end

          flush
          return alpha(to, width, height, flags, **more) unless (%w[a x] & [*comps.chars, *FORMATS.fetch(to)[1].chars]).empty?

          grey = fmt == "gray"
          source = [o[:in_range], full, grey].find { |v| !v.nil? }
          source = source == true ? 1 : source == false ? 0 : source
          raise Error, "scale: gray frames of the limited range" if grey && source == 0

          o[:in_matrix] = matrix if o[:in_matrix] == "auto" && matrix
          dest = o[:out_range].nil? ? (to == "gray" ? 1 : 0) : o[:out_range]
          outs = FORMATS.fetch(to)[0].map { name! }
          nodes << Nodes.custom_node(FF, "scale", names, outs, width: width, height: height,
                                                              flags: Swscale.parse_flags(flags).to_a.sort.join("+"),
                                                              in_format: fmt, out_format: to, in_range: source, out_range: dest,
                                                              in_matrix: o[:in_matrix], out_matrix: o[:out_matrix] || o[:in_matrix],
                                                              params: o[:params].map { |v| Vision.f32(v) })
          self.names = outs
          be(to, width, height)
          self.full = dest != 0
          self.matrix = nil if RGB.include?(to)
        end

        # `scale` from or to a format with a fourth component. Only where ffmpeg does the same as with three of them: of one
        # size, and between RGB and YUV those formats for which that is so.
        def alpha(to, width, height, flags, **more)
          raise Error, "scaling #{fmt} to #{to}: put a format=... without alpha before" unless [width, height] == [w, h]

          new, have = FORMATS.fetch(to)[1], comps
          rgb, was = RGB.include?(to), RGB.include?(fmt)
          if rgb != was
            if was && have != "gbr" && (new.chars & %w[a x]).empty? && !(width.odd? && FORMATS[to][0][-1][0] != 0)
              alpha("gbrp", width, height, flags)
              return scale(to, width, height, flags, **more)
            end
            if rgb && (%w[argb abgr gbrap].include?(to) ? %w[gray yuv444p] : %w[gray yuv420p yuv422p yuv444p]).include?(fmt)
              scale("rgb24", width, height, flags, **more)
              return alpha(to, width, height, flags)
            end
            raise Error, "#{fmt} to #{to}: put a format=... between the two"
          end
          if more.any? { |k, v| k != :params && !v.nil? && v != "auto" }
            raise Error, "scale: a range or a matrix for #{fmt} to #{to}"
          end
          differ = (new.chars.to_set ^ have.chars.to_set) == Set["a", "x"]
          if differ || (to == "gbrap" && have.include?("a")) || (!rgb && (full || sub[0, 3] != FORMATS[to][0][0, 3]))
            raise Error, "#{fmt} to #{to}: put a format=... between the two"
          end

          planes = have.chars.zip(names).to_h
          (new.chars - have.chars).each do |c|
            planes[c] = name!
            node!("opaque", names[0, 1], [planes[c]])
          end
          self.names = new.chars.map { |c| planes.fetch(c) }
          be(to, width, height)
          self.full = false
          self.matrix = nil if rgb
        end
      end

      module_function

      # av_rescale: a * b / c, halves away from 0.
      def near(a, b, c) = (a * b + c.div(2)).div(c)

      # `scale`. fmt: the pixel format that what follows wants. ref: the frame whose size the expressions are about, if it is
      # not this one.
      def scale_filter(f, args, flags, fmt, ref = nil)
        o = T.options("scale", args, SCALE_OPTIONS)
        unless %w[0 false no off].include?(o.fetch("interl", "0")) && %w[init 0].include?(o.fetch("eval", "init"))
          raise Error, "scale: only frames that are not interlaced, and eval=init"
        end

        o["size"] = o.delete("w") if o.key?("w") && !o.key?("h") && !o.key?("size")
        if o.key?("size")
          raise Error, "scale: a size, and a width or a height" if o.key?("w") || o.key?("h")

          o["w"], o["h"] = parse_size(o["size"]).map(&:to_s)
        end
        r = ref || f
        sub, to, own = [r.fmt, fmt, f.fmt].map { |x| [0, 1].map { |i| FORMATS.fetch(x)[0].map { |s| s[i] }.max } }
        env = %w[out_w ow out_h oh].to_h { |k| [k, (-2**31).to_f] }
        env.merge!("in_w" => r.w, "iw" => r.w, "in_h" => r.h, "ih" => r.h, "a" => r.w.to_f / r.h, "hsub" => 1 << sub[0],
                   "vsub" => 1 << sub[1], "ohsub" => 1 << to[0], "ovsub" => 1 << to[1])
        if ref
          env.merge!("main_w" => f.w, "main_h" => f.h, "main_a" => f.w.to_f / f.h, "main_hsub" => 1 << own[0], "main_vsub" => 1 << own[1])
        end
        ew = T::Expression.new(o.fetch("w", "iw"), env.keys)
        eh = T::Expression.new(o.fetch("h", "ih"), env.keys)

        let = lambda do |names, e, otherwise|
          v = integer(e.call(env), "scale: a size").to_i
          v = otherwise if v == 0
          names.each { |n| env[n] = v.to_f }
          v
        end
        let.(%w[out_w ow], ew, r.w)
        h = let.(%w[out_h oh], eh, r.h)
        w = let.(%w[out_w ow], ew, r.w)
        by_w, by_h = [-w, 1].max, [-h, 1].max
        w, h = r.w, r.h if w < 0 && h < 0
        w = near(h, r.w, r.h * by_w) * by_w if w < 0
        h = near(w, r.h, r.w * by_h) * by_h if h < 0
        keep = o.fetch("force_original_aspect_ratio", "0")
        by = T.number(o.fetch("force_divisible_by", "1")).to_i
        keep = { "disable" => "0", "decrease" => "1", "increase" => "2" }.fetch(keep, keep)
        raise Error, "scale: force_original_aspect_ratio or force_divisible_by" unless %w[0 1 2].include?(keep) && by >= 1 && by <= 256

        if keep != "0"
          fit = [near(h, r.w, r.h * by) * by, near(w, r.h, r.w * by) * by]
          pick = keep == "1" ? :min : :max
          w, h = [fit[0], w].public_send(pick), [fit[1], h].public_send(pick)
          up = keep == "2" ? by - 1 : 0
          w, h = (w + up).div(by) * by, (h + up).div(by) * by
        end
        ranges = %w[in_range out_range].to_h do |k|
          raise Error, "scale: #{k}=#{o[k]}" unless RANGES.key?(o.fetch(k, "auto"))

          [k.to_sym, RANGES[o.fetch(k, "auto")]]
        end
        %w[in_color_matrix out_color_matrix].each do |k|
          raise Error, "scale: #{k}=#{o[k]}" if o.key?(k) && !Swscale::MATRICES.key?(o[k])
        end
        raise Error, "scale to #{w}x#{h}" if w < 1 || h < 1 || w * h > 2**28

        f.scale(fmt, w, h, o.fetch("flags", flags), **ranges, in_matrix: o.fetch("in_color_matrix", "auto"),
                                                               out_matrix: o["out_color_matrix"],
                                                               params: %w[param0 param1].map { |k| o.key?(k) ? T.number(o[k]) : Float::NAN })
      end

      # The pixel format that a `scale` which makes `link` converts to: what the next `format` wants, if no other `scale` can.
      def wanted(steps, link, now)
        mixed = false
        todo = [link]
        out = Set[]
        until todo.empty?
          link = todo.pop
          name, args, _, outs = steps.find { |s| s[2].include?(link) }
          if name.nil? || %w[scale scale2ref extractplanes alphaextract mergeplanes].include?(name)
            out << now
          elsif %w[format noformat].include?(name)
            out << format(name, args, now)
          else
            mixed |= pads(name, args) != [1, 1]
            todo.concat(outs)
          end
        end
        if out.size > 1 || (mixed && out != Set[now])
          raise Error, "scale: put a format=... behind it, for what follows does not say which one it makes of #{now}"
        end

        out.first
      end
    end
  end
end
