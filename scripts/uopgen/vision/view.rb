# frozen_string_literal: true
# How a model runs over a video: window, view_of, keeps, groups and synced of scripts/vision_ffmpeg.py, and which frames
# mpdecimate, decimate and thumbnail keep (scripts/vision_filters_content.py).
#
# A frame here, where its pixels are read, is an Array of planes, each [binary String, height, width, channels].
require "digest/md5"
require_relative "frame"

module UopGen
  module Vision
    module Content
      NAMES = %w[mpdecimate decimate thumbnail].freeze

      module_function

      # video: there?(j), planes(j), done(j). Calls out with the number of each frame that is kept, in their order.
      def chosen(name, video, args, &out) = public_send(name, video, args, &out)

      # A plane's numbers, one channel after the other in each pixel.
      def bytes(plane) = plane[0].unpack("C*")

      # vf_mpdecimate.c: a frame goes if no 8x8 block of no plane differs much from the last frame that stayed.
      def mpdecimate(video, args)
        hi, lo, most, keep = args[0, 4].map(&:to_i)
        frac = Vision.f32(args[4].to_f)

        differs = lambda do |a, b|
          h = a[1]
          w = a[2] * a[3] # a packed plane is as wide as its bytes
          next false if h < 8 || w < 16

          # sums of 4x4 cells, from the column 8 on; a block is four of them
          rows = h / 4
          cols = (w - 8) / 4
          x = a[0]
          y = b[0]
          cells = Array.new(rows) { Array.new(cols, 0) }
          (rows * 4).times do |r|
            at = r * w + 8
            line = cells[r / 4]
            (cols * 4).times do |c|
              d = x.getbyte(at + c) - y.getbyte(at + c)
              line[c / 4] += d.abs
            end
          end
          most_over = Vision.f32(Vision.f32((w / 16) * (h / 16)) * frac).to_i
          over = 0
          big = false
          ((h - 8) / 4 + 1).times do |r|
            ((w - 16) / 4 + 1).times do |c|
              sad = cells[r][c] + cells[r][c + 1] + cells[r + 1][c] + cells[r + 1][c + 1]
              big = true if sad > hi
              over += 1 if sad > lo
            end
          end
          big || over > most_over
        end

        ref = nil
        dropped = kept = j = 0
        while video.there?(j)
          cur = video.planes(j)
          drop = false
          unless ref.nil?
            if keep > 0 && -1 < kept && kept < keep
              kept += 1
            elsif !(most > 0 && dropped >= most || most < 0 && dropped - 1 > most)
              drop = cur.zip(ref).none? { |a, b| differs.(a, b) }
            end
          end
          if drop
            dropped = [1, dropped + 1].max
            kept = -1
            video.done(j)
          else
            ref = cur.map { |p| [p[0].dup, *p[1..]] }
            dropped = [-1, dropped - 1].min
            kept = [kept, 0].max
            yield j
          end
          j += 1
        end
      end

      # vf_decimate.c: of every `cycle` frames the one goes that differs least from the frame before it, or the one behind
      # the last change of scene. A rest of fewer frames stays.
      def decimate(video, args)
        cycle, bx, by, chroma, sw, sh = [args[0], *args[3..]].map(&:to_i)
        dup = args[1].to_f
        sc = args[2].to_f

        metrics = lambda do |a, b|
          h = a[0][1]
          w = a[0][2]
          nx = (w + bx / 2 - 1) / (bx / 2)
          ny = (h + by / 2 - 1) / (by / 2)
          diffs = Array.new(ny) { Array.new(nx, 0) }
          (chroma != 0 && a.size > 2 ? 3 : 1).times do |p|
            x = a[p][0]
            y = b[p][0]
            ph = a[p][1]
            pw = a[p][2] * a[p][3]
            hx = bx / 2 >> (p > 0 ? sw : 0)
            hy = by / 2 >> (p > 0 ? sh : 0)
            ph.times do |r|
              line = diffs[r / hy]
              at = r * pw
              pw.times { |c| line[c / hx] += (x.getbyte(at + c) - y.getbyte(at + c)).abs }
            end
          end
          four = nil
          (ny - 1).times do |r|
            (nx - 1).times do |c|
              v = diffs[r][c] + diffs[r][c + 1] + diffs[r + 1][c] + diffs[r + 1][c + 1]
              four = v if four.nil? || v > four
            end
          end
          [four || -1, diffs.sum(&:sum)]
        end

        last = nil
        j = 0
        loop do
          queue = []
          while queue.size < cycle && video.there?(j)
            cur = video.planes(j)
            queue << [j, *(last.nil? ? [2**63 - 1] * 2 : metrics.(last, cur))]
            last = cur.map { |p| [p[0].dup, *p[1..]] }
            j += 1
          end
          if queue.size < cycle
            queue.each { |q| yield q[0] }
            return
          end
          h = last[0][1]
          w = last[0][2]
          scene = (255 * w * h * sc / 100).to_i
          double = (255 * bx * by * dup / 100).to_i
          change = -1
          lowest = 0
          queue.each_with_index do |(_, most, total), i|
            change = i if total > scene
            lowest = i if most < queue[lowest][1]
          end
          drop = change >= 0 && !(queue[lowest][1] < double) ? change : lowest
          queue.each_with_index do |q, i|
            if i == drop
              video.done(q[0])
            else
              yield q[0]
            end
          end
        end
      end

      # vf_thumbnail.c: of every n frames the one whose histogram is closest to their mean one, in double, and of a rest too.
      def thumbnail(video, args)
        n = args[0].to_i
        offset = args[1].to_i # of the first of three bytes in a packed pixel

        histogram = lambda do |j|
          planes = video.planes(j)
          packed = planes[0][3] > 1
          got = []
          3.times do |c|
            data, _, _, channels = packed ? planes[0] : planes[c]
            break if data.nil?

            count = Array.new(256, 0)
            if packed
              (offset + c).step(data.bytesize - 1, channels) { |at| count[data.getbyte(at)] += 1 }
            else
              data.each_byte { |v| count[v] += 1 }
            end
            got.concat(count)
          end
          got
        end

        j = 0
        while video.there?(j)
          batch = []
          while batch.size < n && video.there?(j)
            batch << [j, histogram.(j)]
            j += 1
          end
          mean = batch.map { |_, h| h }.transpose.map { |column| column.sum.to_f / batch.size }
          errors = batch.map do |_, h|
            total = 0.0
            mean.each_with_index do |m, i|
              d = m - h[i]
              total += d * d
            end
            total
          end
          best = batch[errors.index(errors.min)][0] # the first of the least
          batch.each { |k, _| video.done(k) if k != best }
          yield best
        end
      end
    end

    module FFmpeg
      module_function

      # The property `window` of a model, names as Symbols; edges, view and sync hold Strings.
      def window(model)
        text = model.meta.fetch("window", "frames=0 first=0 step=1 after=0 late=0 full=0 least=1 end=1")
        got = { edges: [], view: [], numbered: [], state: [0], sync: [] }
        text.split.each do |part|
          k, v = part.split("=", 2)
          got[k.to_sym] = case k
                          when "edges" then v.split(",")
                          when "view" then v.split(";")
                          when "sync" then v.split(":")
                          else v.split(",").map(&:to_i)
                          end
        end
        got
      end

      # The frames that vf_random.c answers of n, one after the other: it keeps `size` of them and answers the one that
      # av_lfg_get picks, in whose place the next one goes; at the end it answers what it has from the last place to the first.
      def lfg(seed, n, size)
        state = Array.new(64, 0)
        tmp = "\0".b * 16
        8.step(63, 4) do |i|
          tmp = Digest::MD5.digest([seed].pack("L<") + [i].pack("C") + tmp.byteslice(5, 16))
          state[i, 4] = tmp.unpack("L<4")
        end
        kept = (0...[n, size].min).to_a
        out = []
        (size...n).each_with_index do |frame, i|
          state[i & 63] = (state[(i - 24) & 63] + state[(i - 55) & 63]) & 0xffff_ffff
          at = state[i & 63] % size
          out << kept[at]
          kept[at] = frame
        end
        out + kept.reverse
      end

      # a / b rounded to a whole number, both from 0 on: down, up, or near, with halves up.
      def rounded(a, b, how) = how == "near" ? (2 * a + b) / (2 * b) : (a + (b - 1) * (how == "up" ? 1 : 0)) / b

      # The last frame whose number times a / b is rounded to i or less.
      def fps_source(a, b, how, i)
        return -(-(2 * i + 1) * b / (2 * a)) - 1 if how == "near"

        how == "up" ? i * b / a : -(-(i + 1) * b / a) - 1
      end

      # get.(i) -> [the number of frame i of a video, nil], or [nil, how many frames there are] if there is no frame i. The
      # same for the video that the operation `op` of Frame.reorder makes of it.
      def view_op(op, get)
        name, *args = op.split(":", -1)
        length = -> { get.(1 << 62)[1] }
        case name
        when "trim"
          first, fin = args.map(&:to_i)
          lambda do |i|
            if i < fin - first
              got = get.(first + i)
              next got if got[1].nil?
            end
            [nil, [0, [length.(), fin].min - first].max]
          end
        when "tpad"
          before, after = args.map(&:to_i)
          lambda do |i|
            next get.(0) if i < before

            got = get.(i - before)
            next got if got[1].nil?

            n = got[1]
            next get.(n - 1) if n > 0 && i < before + n + after

            [nil, n > 0 ? before + n + after : 0]
          end
        when "loop"
          times, size, first = args.map(&:to_i)
          lambda do |i|
            next get.(i) if i < first

            last = get.(first + size - 1)
            kept = last[1].nil? ? size : [0, last[1] - first].max
            next get.(i) if kept == 0
            next get.(first + (i - first) % kept) if i - first < kept * (times + 1)

            got = get.(i - kept * times)
            got[1].nil? ? got : [nil, got[1] + kept * times]
          end
        when "freeze" # frames first..last are frame `source`
          first, last, source = args.map(&:to_i)
          lambda do |i|
            got = get.(i)
            next got unless first <= i

            taken = get.(source)
            if !taken[1].nil? && first <= last # there is no such frame: the video ends where it is wanted
              next [nil, first] if taken[1] > first

              next got
            end
            i <= last && got[1].nil? ? taken : got
          end
        when "fps"
          a = args[0].to_i
          b = args[1].to_i
          lambda do |i|
            got = get.(fps_source(a, b, args[2], i))
            next got if got[1].nil?

            n = got[1]
            count = n > 0 ? rounded(n * a, b, args[3]) : 0
            i < count ? get.(n - 1) : [nil, count]
          end
        when "setpts" then get
        when "select"
          head = args[0].to_i
          period = args[1].to_i
          prefix, rest = args[2..].map { |a| a.split(".").reject(&:empty?).map(&:to_i) }
          lambda do |i|
            want = nil
            if i < prefix.size
              want = prefix[i]
            elsif !rest.empty?
              turns, k = (i - prefix.size).divmod(rest.size)
              want = head + turns * period + rest[k]
            end
            unless want.nil?
              got = get.(want)
              next got if got[1].nil?
            end
            n = length.()
            [nil, prefix.count { |v| v < n } + rest.sum { |v| [0, -((head + v - n) / period)].max }]
          end
        when "reverse"
          lambda do |i|
            n = length.()
            i < n ? get.(n - 1 - i) : [nil, n]
          end
        else
          raise Error, "no operation #{name} on frames" unless name == "random"

          seed, size = args.map(&:to_i)
          made = nil
          lambda do |i|
            made ||= lfg(seed, length.(), size)
            i < made.size ? get.(made[i]) : [nil, made.size]
          end
        end
      end

      # The frames of a video for Content.
      class Source
        def initialize(get, frames, release)
          @get, @frames, @release = get, frames, release
        end

        def there?(j) = @get.(j)[1].nil?
        def planes(j) = @frames.(j)
        def done(j) = @release.(j)
      end

      def content(name, args, video)
        made = Enumerator.new { |out| Content.chosen(name, video, args) { |j| out << j } }
        kept = []
        lambda do |i|
          while kept.size <= i
            begin
              kept << made.next
            rescue StopIteration
              return [nil, kept.size]
            end
          end
          [kept[i], nil]
        end
      end

      def cached(get)
        got = {}
        ->(i) { got[i] ||= get.(i) }
      end

      # For the operations of Frame.reorder on a video that `have` is of (see groups): [that function for the video they make,
      # the number that its frame i has in the video].
      def view_of(ops, have, frames = nil, release = ->(_) {})
        get = lambda do |i|
          n = have.(i)
          n > i ? [i, nil] : [nil, n]
        end
        ops.each_with_index do |op, k|
          name, *args = op.split(":", -1)
          if Content::NAMES.include?(name)
            raise Error, "#{name}: it needs the frames, which are not here" if k > 0 || frames.nil?

            get = content(name, args, Source.new(get, frames, release))
          else
            get = view_op(op, get)
          end
          get = cached(get)
        end
        has = lambda do |i|
          got = get.(i)
          got[1].nil? ? i + 1 : got[1]
        end
        [has, ->(i) { get.(i)[0] }]
      end

      # The first frame of the video that the frames from i on of what `ops` make of it may be.
      def keeps(ops, i)
        ops.reverse_each do |op|
          name, *args = op.split(":", -1)
          case name
          when "trim" then i += args[0].to_i
          when "tpad" then i = [0, i - args[0].to_i].max
          when "freeze" then i = [i, args[2].to_i].min
          when "fps"
            a = args[0].to_i
            b = args[1].to_i
            i = [0, fps_source(a, b, args[2], i) - b / a - 2].max # the last frame may be taken again
          when "select", "setpts", *Content::NAMES then nil # a frame that select keeps does not come before its number there
          else return 0 # they go back: all are kept
          end
        end
        i
      end

      # The frames of the video that a run takes; counted: the further inputs of the model, which say their numbers.
      class Numbers < Array
        attr_accessor :counted

        def initialize(*)
          super
          @counted = []
        end
      end

      def number(n) = [n].pack("L<") # as the input of a model that counts has it, 1 x 4 bytes

      # How a model runs over a video: yields for each run (the numbers of its input frames, how many of its results there
      # are, its edges among those that the property names). have: the number of frames, or a lambda of i that says how many
      # of the first i + 1 frames there are. So a video can be read on the way. frames.(j): the planes of frame j, for the
      # filters that keep frames by what is in them, which call release.(j) for those that they drop.
      def groups(model, have, frames = nil, release = ->(_) {})
        return enum_for(:groups, model, have, frames, release) unless block_given?

        if have.is_a?(Integer)
          total = have
          have = ->(i) { [total, i + 1].min }
        end
        w = window(model)
        first, step, full, least, fin = %i[first step full least end].map { |k| w[k][0] }
        source = ->(i) { i }
        have, source = view_of(w[:view], have, frames, release) unless w[:view].empty?
        n = have.(least - 1)
        raise Error, "#{n} frames: the filters want #{least} or more" if n > 0 && n < least

        t = first
        while n > 0
          there = w[:after].map { |a| have.(t + a) > t + a }
          count = there.index(false) || there.size
          if count == 0
            raise Error, "the last frames make no whole group" if full != 0 && have.(t) > t

            return
          end
          at = w[:frames].map { |k| [[t + k, 0].max, have.([t + k, 0].max)] }
          edges = w[:edges].select { |e| e == "first" ? t == first : have.(t + step + w[:after][0]) <= t + step + w[:after][0] }
          numbers = Numbers.new(at.map { |i, seen| source.(i < seen ? i : seen - fin) })
          numbers.counted = w[:numbered].map do |k|
            i = [t + k, 0].max
            seen = have.(i)
            number(i < seen ? i : seen - fin)
          end
          yield numbers, count, edges
          t += step
        end
      end

      # As `groups`, for a model of several videos: have[k].(i) says how many of the first i + 1 frames of video k there are.
      # For each run: [[video, number of its frame], ...], 1, []. The property's sync: "longest", "shortest", "first",
      # "concat", "xfade:s:e" (the first frame of the transition and its last), "main" (longest, the first one not ending
      # first) and "freeze:first:last:replace".
      def synced(model, have)
        return enum_for(:synced, model, have) unless block_given?

        kind, *at = window(model)[:sync]
        at = at.map(&:to_i)
        inputs = have.size
        there = ->(k, i) { have[k].(i) > i }
        run = lambda do |numbers, n = nil|
          got = Numbers.new(numbers.each_with_index.map { |i, k| [k, i] })
          got.counted = [number(n)] unless n.nil?
          [got, 1, []]
        end
        all = (0...inputs).to_a
        all.each { |k| raise Error, "the video of input #{k} has no frame" unless there.(k, 0) }
        held = ->(i) { all.map { |k| [i, have[k].(i) - 1].min } }
        case kind
        when "main"
          (0..).each do |i|
            return unless all.any? { |k| there.(k, i) }
            raise Error, "premultiply: the first video ends before the second" unless there.(0, i) # premultiply.c then ends after one frame more

            yield(*run.(held.(i)))
          end
        when "longest", "shortest", "first"
          done = { "longest" => ->(i) { all.none? { |k| there.(k, i) } }, "shortest" => ->(i) { !all.all? { |k| there.(k, i) } },
                   "first" => ->(i) { !there.(0, i) } }.fetch(kind)
          (0..).each do |i|
            return if done.(i)

            yield(*run.(held.(i)))
          end
        when "xfade"
          first, last = at
          (0..).each do |i|
            if i < first
              raise Error, "xfade: the first video ends before the transition begins" unless there.(0, i)

              yield(*run.([i, 0], i))
              next
            end
            raise Error, "xfade: the first video ends before the transition begins" if i == first && !there.(0, i)
            return unless there.(1, i - first)

            faded = i <= last && there.(0, i)
            yield(*run.([faded ? i : have[0].(i) - 1, i - first], faded ? i : last + 1))
          end
        when "concat"
          raise Error, "concat: a first video of one frame, whose second would begin at the same time" unless there.(0, 1)

          (0..).each do |i|
            if there.(0, i)
              yield(*run.([i, 0], 0))
              next
            end
            ended = have[0].(i)
            return unless there.(1, i - ended)

            yield(*run.([ended - 1, i - ended], 1))
          end
        else
          raise Error, "the videos go together in no known way: #{kind}" unless kind == "freeze"

          first, last, replace = at
          raise Error, "freezeframes: the second video has no frame #{replace}" unless there.(1, replace)

          (0..).each do |i|
            return unless there.(0, i)

            yield(*run.([i, replace], first <= i && i <= last ? 1 : 0))
          end
        end
      end
    end
  end
end
