# frozen_string_literal: true
# The text of ffmpeg's filter graphs, as libavfilter 6.1.1 reads them: scripts/vision_ffmpeg_text.py in Ruby.
require_relative "onnx"

module UopGen
  module Vision
    module Text
      module_function

      # Where Python's math raises (and C would have a NaN or an infinity), this raises too
      class Undefined < StandardError; end

      def finite_result(v, *from)
        raise Undefined if from.all?(&:finite?) && !v.finite?

        v
      end

      def domain(v)
        yield
      rescue Math::DomainError
        raise Undefined
      end

      def div(a, b) = b != 0 ? a / b : a * Float::INFINITY

      def round(a)
        return a if !a.finite? || a.abs >= 2.0**52

        n = a.abs.floor
        v = (n + (a.abs - n >= 0.5 ? 1 : 0)).to_f
        a.negative? || (a == 0 && 1.0 / a < 0) ? -v : v
      end

      def clip(a, lo, hi) = lo.nan? || hi.nan? || lo > hi ? Float::NAN : [[a, lo].max, hi].min

      def m1(&f) = ->(a) { domain(a) { finite_result(f.(a), a) } }

      def whole_f(sym) = ->(a) { a.finite? ? a.public_send(sym).to_f : a }

      def pow(a, b)
        domain(a) do
          r = a**b
          raise Undefined unless r.is_a?(Float)
          raise Undefined if r.nan? && !a.nan? && !b.nan?

          finite_result(r, a, b)
        end
      end

      def bool(x) = x ? 1.0 : 0.0

      def int_of(a)
        raise Undefined unless a.finite?

        a.to_i
      end

      FUNCS = {
        "sin" => [1, m1 { |a| Math.sin(a) }], "cos" => [1, m1 { |a| Math.cos(a) }], "tan" => [1, m1 { |a| Math.tan(a) }],
        "exp" => [1, m1 { |a| Math.exp(a) }],
        "log" => [1, ->(a) { a <= 0 ? raise(Undefined) : Math.log(a) }],
        "atan" => [1, m1 { |a| Math.atan(a) }], "asin" => [1, m1 { |a| Math.asin(a) }], "acos" => [1, m1 { |a| Math.acos(a) }],
        "sinh" => [1, m1 { |a| Math.sinh(a) }], "cosh" => [1, m1 { |a| Math.cosh(a) }], "tanh" => [1, m1 { |a| Math.tanh(a) }],
        "abs" => [1, ->(a) { a.abs }], "sqrt" => [1, m1 { |a| Math.sqrt(a) }], "pow" => [2, ->(a, b) { pow(a, b) }],
        "hypot" => [2, ->(a, b) { Math.hypot(a, b) }],
        "floor" => [1, whole_f(:floor)], "ceil" => [1, whole_f(:ceil)], "trunc" => [1, whole_f(:truncate)],
        "round" => [1, ->(a) { round(a) }],
        "mod" => [2, ->(a, b) { q = div(a, b); raise Undefined unless q.finite?; a - q.floor * b }],
        "min" => [2, ->(a, b) { a < b ? a : b }], "max" => [2, ->(a, b) { a > b ? a : b }],
        "eq" => [2, ->(a, b) { bool(a == b) }], "gt" => [2, ->(a, b) { bool(a > b) }], "gte" => [2, ->(a, b) { bool(a >= b) }],
        "lt" => [2, ->(a, b) { bool(a < b) }], "lte" => [2, ->(a, b) { bool(a <= b) }], "not" => [1, ->(a) { bool(a == 0) }],
        "between" => [3, ->(a, lo, hi) { bool(lo <= a && a <= hi) }], "clip" => [3, ->(a, lo, hi) { clip(a, lo, hi) }],
        "sgn" => [1, ->(a) { ((a > 0 ? 1 : 0) - (a < 0 ? 1 : 0)).to_f }],
        "lerp" => [3, ->(a, b, t) { a + (b - a) * t }],
        "squish" => [1, ->(a) { e = Math.exp(4 * a); finite_result(e, a); 1 / (1 + e) }],
        "gauss" => [1, ->(a) { Math.exp(-a * a / 2) / Math.sqrt(2 * Math::PI) }],
        "atan2" => [2, ->(a, b) { Math.atan2(a, b) }],
        "bitand" => [2, ->(a, b) { (int_of(a) & int_of(b)).to_f }], "bitor" => [2, ->(a, b) { (int_of(a) | int_of(b)).to_f }]
      }.freeze

      SIGNS = { "add" => ->(a, b) { a + b }, "mul" => ->(a, b) { a * b }, "div" => ->(a, b) { div(a, b) }, "neg" => ->(a) { -a },
                "pow" => ->(a, b) { pow(a, b) } }.freeze

      BARE = %w[lerp squish gauss].freeze

      # A node of the parsed expression: a lambda env -> Float; bare: ffmpeg 6.1 forgets the sign before these
      Fn = Struct.new(:f, :bare) do
        def call(env) = f.call(env)
      end

      # Text -> a function of the variables (`used` has those it names). funcs: name => ->(env, *x) with `takes` numbers.
      # work: what computes a function or a sign in place of Ruby, work.(name, values) (Python's `do`). signs: a minus before
      # lerp and the like counts. Call with call(env), env: name => Float.
      class Expression
        attr_reader :used, :text

        def initialize(text, names = [], funcs: nil, takes: 1, work: nil, signs: false)
          @text, @names, @funcs, @takes, @work, @signs = text, names.to_a.sort_by { |n| -n.length }, funcs || {}, takes, work, signs
          @s = text.gsub(/\s/, "")
          @used = []
          @f = sum
          bad unless @s.empty?
        end

        # What `work` or the variables make, which need not be a number.
        def value(env) = @f.call(env)

        def call(env = {})
          Float(@f.call(env))
        rescue Undefined, FloatDomainError
          raise Error, "the expression '#{text}' has no value ffmpeg's would be sure to equal"
        end

        private

        def fn(bare = false, &block) = Fn.new(block, bare)

        def sign(name, *v) = @work ? @work.call(name, *v) : SIGNS[name].call(*v)

        def bad
          raise Error, "the expression '#{text}' is not understood at '#{@s}'"
        end

        def take(c)
          return false unless @s.start_with?(c)

          @s = @s[c.length..]
          true
        end

        def sum
          f = term
          while @s.start_with?("+", "-") # the sign belongs to the next term
            f = binary("add", f, term) # in binary, so that the node holds this step's two, not the variables of the loop
          end
          f
        end

        def term
          f = factor
          while @s.start_with?("*", "/")
            what = @s[0] == "*" ? "mul" : "div"
            @s = @s[1..]
            f = binary(what, f, factor)
          end
          f
        end

        def binary(what, a, b) = fn { |e| sign(what, a.call(e), b.call(e)) }

        def signed
          s = 1
          if @s.start_with?("+", "-")
            s = @s[0] == "+" ? 1 : -1
            @s = @s[1..]
          end
          [s, primary]
        end

        def factor # the sign is applied last: -2^2 is -4; and 2^3^2 is 8^2
          s, f = signed
          while take("^")
            t, b = signed
            f = binary("pow", f, t < 0 ? negative(b) : b)
          end
          s < 0 ? negative(f) : f
        end

        def negative(f) = f.bare && !@signs ? f : fn { |e| sign("neg", f.call(e)) }

        def args
          out = [sum]
          out << sum while take(",")
          bad unless take(")")
          out
        end

        def primary
          if (m = /\A0[xX]\h+(?![A-Za-z_0-9.])/.match(@s))
            @s = m.post_match
            v = m[0].to_i(16).to_f
            return fn { v }
          end
          if (m = /\A(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?(?![A-Za-z_0-9.])/.match(@s))
            @s = m.post_match
            v = Float(m[0].sub(/\.(?=\z|[eE])/, ".0").sub(/\A\./, "0."))
            return fn { v }
          end
          if take("(")
            f = sum
            bad unless take(")")
            return f
          end
          m = /\A[A-Za-z_]\w*/.match(@s)
          bad unless m
          name = m[0]
          @s = m.post_match
          if @names.include?(name)
            @used << name unless @used.include?(name)
            return fn { |e| e.fetch(name) }
          end
          if %w[PI E PHI].include?(name)
            v = { "PI" => Math::PI, "E" => Math::E, "PHI" => (1 + 5**0.5) / 2 }[name]
            return fn { v }
          end
          if take("(")
            a = args
            if %w[if ifnot].include?(name) && [2, 3].include?(a.size)
              other = a.size == 3 ? a[2] : fn { 0.0 }
              return fn { |e| @work.call(name, a[0].call(e), a[1].call(e), other.call(e)) } if @work

              want = name == "if"
              return fn { |e| (a[0].call(e) != 0) == want ? a[1].call(e) : other.call(e) }
            end
            if FUNCS.key?(name) && a.size == FUNCS[name][0]
              impl = FUNCS[name][1]
              return fn(BARE.include?(name)) do |e|
                v = a.map { |x| x.call(e) }
                @work ? @work.call(name, *v) : impl.call(*v)
              end
            end
            if @funcs.key?(name) && a.size == @takes
              @used << name unless @used.include?(name)
              return fn { |e| @funcs[name].call(e, *a.map { |x| x.call(e) }) }
            end
          end
          @s = name + @s
          bad
        end
      end

      def number(text) = Expression.new(text).call({})

      # --- The filter graph's text.

      BLANK = " \n\t\r"

      def lstrip(s) = s.sub(/\A[ \n\t\r]+/, "")

      # av_get_token: [text without quotes and backslashes, the rest from the first of `ends`].
      def token(s, ends)
        s = lstrip(s)
        out = +""
        keep = 0
        i = 0
        while i < s.length && !ends.include?(s[i])
          if s[i] == "\\" && i + 1 < s.length
            out << s[i + 1]
            i += 2
            keep = out.length
          elsif s[i] == "'"
            stop = s.index("'", i + 1) || s.length
            out << s[i + 1...stop].to_s
            i = stop + 1
            keep = out.length
          else
            out << s[i]
            i += 1
          end
        end
        [out[0, keep] + out[keep..].sub(/[ \n\t\r]+\z/, ""), s[i..] || ""]
      end

      def labels(s)
        out = []
        s = s.lstrip
        while s.start_with?("[")
          raise Error, "a label without ]" unless s.include?("]")

          name, s = s[1..].split("]", 2)
          out << name
          s = s.to_s.lstrip
        end
        [out, s]
      end

      # The filters of a graph as [[name, arguments, labels before, labels behind]] for each chain.
      def parse_graph(text)
        chains = []
        s = text
        until s.strip.empty?
          filters = []
          loop do
            into, s = labels(s)
            m = /\A\s*(\w+)(@\w+)?\s*/.match(s)
            raise Error, "no filter at '#{s[0, 40]}'" unless m

            s = m.post_match
            args = ""
            args, s = token(s[1..], "[],;") if s.start_with?("=")
            out, s = labels(s)
            filters << [m[1], args, into, out]
            if s.start_with?(",")
              s = s[1..]
              next
            end
            raise Error, "the graph '#{text}' is not understood at '#{s[0, 40]}'" if !s.empty? && !s.start_with?(";")

            s = s[1..] || ""
            break
          end
          chains << filters
        end
        chains
      end

      # The name of a link that nothing in the graph makes: a video of an input file (nil, "#1", ...), else the label.
      def video(label)
        return nil if label.nil? || /\A(?:in|0(:v(:0)?)?)\z/.match?(label.to_s)

        m = /\A([1-3])(:v(:0)?)?\z/.match(label.to_s)
        m ? "##{m[1]}" : label
      end

      # [[[name, arguments, inputs, outputs], ...] in an order in which they can run, the name of the result].
      # pads: ->(name, arguments) { [number of inputs, of outputs] }.
      def link(text, pads)
        steps = []
        count = 0
        parse_graph(text).each do |chain|
          free = nil # what the filter before left without labels
          chain.each do |name, args, into, out|
            n, m = pads.call(name, args)
            if free.nil?
              free = [nil] * [n - into.size, 0].max
            elsif free.size > n
              raise Error, "#{name}: #{free.size} inputs"
            end
            ins = into + free
            outs = out.dup
            while outs.size < m
              count += 1
              outs << count
            end
            raise Error, "#{name}=#{args} has #{n} inputs and #{m} outputs" unless ins.size == n && outs.size == m

            free = outs[out.size..]
            steps << [name, args, ins, outs]
          end
        end
        made = steps.flat_map { |s| s[3] }
        outside = steps.flat_map { |s| s[2].each_with_index.reject { |i, _| made.include?(i) }.map { |_, j| [s[2], j] } }
        if outside.size > 1 && outside.any? { |ins, j| ins[j].nil? }
          # without any label they are the videos of the inputs, one after the other, as ffmpeg hands them out
          unless outside.all? { |ins, j| ins[j].nil? } && outside.size <= 3
            raise Error, "the graph '#{text}' has an input without a label"
          end

          outside.drop(1).each_with_index { |(ins, j), k| ins[j] = "#{k + 1}:v" }
        end
        steps.each { |s| s[2] = s[2].map { |i| made.include?(i) ? i : video(i) } }
        read = steps.flat_map { |s| s[2] }.reject { |i| i.nil? || i.to_s.start_with?("#") }
        ends = made.reject { |o| read.include?(o) }
        if made.uniq.size != made.size || read.uniq.size != read.size || !(read - made).empty? || ends.size != 1
          raise Error, "the graph '#{text}' does not go from the video to one result"
        end

        sources = steps.flat_map { |s| s[2] }.select { |i| i.nil? || i.to_s.start_with?("#") }.uniq
        if !sources.include?(nil) && (!sources.empty? || steps.all? { |s| !s[2].empty? })
          raise Error, "the graph '#{text}' does not read the first video"
        end

        done = sources.to_h { |s| [s, true] }
        order = []
        until steps.empty?
          ready = steps.find { |s| s[2].all? { |i| done.key?(i) } }
          raise Error, "the graph '#{text}' has a loop" unless ready

          steps.delete_at(steps.index { |s| s.equal?(ready) })
          ready[3].each { |o| done[o] = true }
          order << ready
        end
        [order, ends[0]]
      end

      # The options a filter is given, by position in `order` or by name.
      def options(name, args, order, constants = nil)
        out = {}
        named = false
        at = 0
        short = order.to_h { |k| [k, k.split("/")[0]] }
        names = short.flat_map { |k, v| k.split("/").map { |n| [n, v] } }.to_h
        until args.empty?
          if (m = /\A\s*(\w+)\s*=/.match(args))
            named = true
            key = m[1]
            args = m.post_match
          else
            raise Error, "#{name}: more options than it has at '#{args}'" if named || at >= order.size

            key = short[order[at]]
            at += 1
          end
          value, args = token(args, ":")
          args = args[1..] || ""
          raise Error, "#{name}: the option #{key} is not supported" unless names.key?(key)

          out[names[key]] = (constants || {}).fetch(value, value)
        end
        out
      end

      # --- Colours

      COLOURS = <<~T.split.each_slice(2).to_h { |n, rgb| [n, rgb.to_i(16)] }.freeze
        aliceblue f0f8ff antiquewhite faebd7 aqua 00ffff aquamarine 7fffd4 azure f0ffff beige f5f5dc bisque ffe4c4 black 000000
        blanchedalmond ffebcd blue 0000ff blueviolet 8a2be2 brown a52a2a burlywood deb887 cadetblue 5f9ea0 chartreuse 7fff00
        chocolate d2691e coral ff7f50 cornflowerblue 6495ed cornsilk fff8dc crimson dc143c cyan 00ffff darkblue 00008b
        darkcyan 008b8b darkgoldenrod b8860b darkgray a9a9a9 darkgreen 006400 darkkhaki bdb76b darkmagenta 8b008b
        darkolivegreen 556b2f darkorange ff8c00 darkorchid 9932cc darkred 8b0000 darksalmon e9967a darkseagreen 8fbc8f
        darkslateblue 483d8b darkslategray 2f4f4f darkturquoise 00ced1 darkviolet 9400d3 deeppink ff1493 deepskyblue 00bfff
        dimgray 696969 dodgerblue 1e90ff firebrick b22222 floralwhite fffaf0 forestgreen 228b22 fuchsia ff00ff gainsboro dcdcdc
        ghostwhite f8f8ff gold ffd700 goldenrod daa520 gray 808080 green 008000 greenyellow adff2f honeydew f0fff0 hotpink ff69b4
        indianred cd5c5c indigo 4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lavenderblush fff0f5 lawngreen 7cfc00
        lemonchiffon fffacd lightblue add8e6 lightcoral f08080 lightcyan e0ffff lightgoldenrodyellow fafad2 lightgreen 90ee90
        lightgrey d3d3d3 lightpink ffb6c1 lightsalmon ffa07a lightseagreen 20b2aa lightskyblue 87cefa lightslategray 778899
        lightsteelblue b0c4de lightyellow ffffe0 lime 00ff00 limegreen 32cd32 linen faf0e6 magenta ff00ff maroon 800000
        mediumaquamarine 66cdaa mediumblue 0000cd mediumorchid ba55d3 mediumpurple 9370d8 mediumseagreen 3cb371
        mediumslateblue 7b68ee mediumspringgreen 00fa9a mediumturquoise 48d1cc mediumvioletred c71585 midnightblue 191970
        mintcream f5fffa mistyrose ffe4e1 moccasin ffe4b5 navajowhite ffdead navy 000080 oldlace fdf5e6 olive 808000
        olivedrab 6b8e23 orange ffa500 orangered ff4500 orchid da70d6 palegoldenrod eee8aa palegreen 98fb98 paleturquoise afeeee
        palevioletred d87093 papayawhip ffefd5 peachpuff ffdab9 peru cd853f pink ffc0cb plum dda0dd powderblue b0e0e6
        purple 800080 red ff0000 rosybrown bc8f8f royalblue 4169e1 saddlebrown 8b4513 salmon fa8072 sandybrown f4a460
        seagreen 2e8b57 seashell fff5ee sienna a0522d silver c0c0c0 skyblue 87ceeb slateblue 6a5acd slategray 708090 snow fffafa
        springgreen 00ff7f steelblue 4682b4 tan d2b48c teal 008080 thistle d8bfd8 tomato ff6347 turquoise 40e0d0 violet ee82ee
        wheat f5deb3 white ffffff whitesmoke f5f5f5 yellow ffff00 yellowgreen 9acd32
      T

      # av_parse_color: a colour's name, or #RRGGBB[AA] or 0x..., and @alpha -> [r, g, b, a].
      def colour(text)
        name, _, alpha = text.partition("@")
        m = /\A(?:#|0[xX])?(\h{6})(\h{2})?\z/.match(name)
        if COLOURS.key?(name.downcase)
          rgb, a = COLOURS[name.downcase], 255
        elsif m
          rgb, a = m[1].to_i(16), (m[2] || "ff").to_i(16)
        else
          raise Error, "the colour #{text}"
        end
        unless alpha.empty?
          if /\A0[xX]\h+\z/.match?(alpha)
            a = alpha.to_i(16)
          elsif /\A\d*\.?\d*\z/.match?(alpha) && alpha != "."
            a = (255 * alpha.to_f).to_i
          else
            raise Error, "the colour #{text}"
          end
          raise Error, "the colour #{text}" if a > 255
        end
        [rgb >> 16, (rgb >> 8) & 255, rgb & 255, a]
      end

      # A boolean option.
      def switch(text)
        return true if %w[1 true yes on y enable enabled].include?(text.downcase)
        return false if %w[0 false no off n disable disabled].include?(text.downcase)

        raise Error, "#{text} is not true or false"
      end
    end
  end
end
