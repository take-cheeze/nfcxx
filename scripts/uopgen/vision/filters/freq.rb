# frozen_string_literal: true
# Filters that work on a picture's spectrum: the operators of scripts/vision_filters_freq.py and their options from
# scripts/vision_ffmpeg_freq.py. The Fourier transforms are radix-2 in float32 operators, a result is within 1 of ffmpeg's.
require_relative "options"

module UopGen
  module Vision
    module FreqOps
      module_function

      F = Vision.method(:f32)

      # A Real that is known to be at most `most` in size, which its operands' ranges do not tell.
      def within(t, most) = t.made(t.name, -most, most)

      def size_of(t) = [t.lo.abs, t.hi.abs, 1.0].max

      # values along the axis, the same in every block and every row or column.
      def factors(g, axis, values, h, w)
        all = values * ((axis == 3 ? w : h) / values.size)
        axis == 3 ? g.real_cols(all, h, :float32) : g.real_rows(all, w, :float32)
      end

      # The transforms of length n, a power of 2, of each run of n places along the axis. inverse: not divided by n.
      def fft(g, re, im, axis, n, inverse, imaginary: true)
        h = re.h
        w = re.w
        long = axis == 3 ? w : h
        bits = n.bit_length - 1
        order = (0...n).map { |i| format("%0#{bits}b", i).reverse.to_i(2) }
        base = Array.new(long) { |i| i / n * n }
        local = Array.new(long) { |i| i % n }
        places = ->(f) { Array.new(long) { |i| base[i] + f.(local[i]) } }
        at = places.(->(l) { order[l] })
        re = g.pick(re, axis, at)
        im = g.pick(im, axis, at)
        most = [size_of(re), size_of(im)].max
        bits.times do |stage|
          half = 1 << stage
          first = places.(->(l) { l & ~half })
          second = places.(->(l) { l | half })
          sign = (0...n).map { |l| l & half != 0 ? -1.0 : 1.0 }
          angle = (0...n).map { |l| (inverse ? 2 : -2) * Math::PI * (l & (half - 1)) / (2 * half) }
          ar = g.pick(re, axis, first)
          ai = g.pick(im, axis, first)
          br = g.pick(re, axis, second)
          bi = g.pick(im, axis, second)
          cos = sign.zip(angle).map { |s, a| s * Math.cos(a) }
          sin = sign.zip(angle).map { |s, a| s * Math.sin(a) }
          last = stage == bits - 1
          if stage == 0 # the factor is 1
            s = factors(g, axis, sign, h, w)
            re, im = ar + br * s, ai + bi * s
          else
            c = factors(g, axis, cos, h, w)
            s = factors(g, axis, sin, h, w)
            re = ar + within(br * c - bi * s, most * 2)
            im = imaginary || !last ? ai + within(bi * c + br * s, most * 2) : im
          end
          most *= 2
          re = within(re, most)
          im = within(im, most)
        end
        [re, im]
      end

      # --- fftdnoiz, a block's transform, its small coefficients made smaller, and back

      def fftdnoiz(g, planes, a)
        block = a["block"]
        over = a["overlap"]
        hard = a["hard"]
        sigma = F.(a["sigma"])
        amount = F.(a["amount"])
        step = block - over
        half = over / 2
        limit = F.(1.0 - amount)
        depthless = F.(sigma / F.(block * block))
        # the window: hanning of block + 1 places, and the products of two of them
        lut = (0..block).map { |i| F.(0.5 * (1 - Math.cos(2 * Math::PI * i / block))) }
        window = Array.new(block) { |y| Array.new(block) { |x| F.(lut[y] * lut[x]) } }
        scale = F.(1.0 / F.(block * block))
        planes.map do |p|
          nx = (p.w + step - 1) / step
          ny = (p.h + step - 1) / step
          # the places of the blocks, and in each how many rows and columns are read
          in_y, in_x = [[p.h, ny], [p.w, nx]].map do |long, count|
            (0...count).map { |k| (0...block).map { |i| [i, [block, long - k * step + half].min - 1].min } }
          end
          rows = in_y.each_with_index.flat_map { |at, k| at.map { |i| (k * step + i - half).abs } }
          cols = in_x.each_with_index.flat_map { |at, k| at.map { |i| k * step + (i - half).abs } }
          h = ny * block
          w = nx * block
          x = g.real(g.pick(g.pick(p, 2, rows), 3, cols))
          # (what stands again has the window of where it was read)
          x *= scale
          wx = in_x.flatten
          x *= g.real_plane(in_y.flatten.map { |r| wx.map { |c| window[r][c] } })
          zero = g.real_plane(Array.new(h) { Array.new(w, 0.0) })
          re, im = fft(g, x, zero, 3, block, false)
          re, im = fft(g, re, im, 2, block, false)
          squares = within(re * re, size_of(re)**2)
          power = squares + within(im * im, size_of(im)**2)
          power = power.made(power.name, 0, power.hi)
          if hard != 0
            full = g.real_plane(Array.new(h) { Array.new(w, 1.0) })
            factor = g.real_above(depthless, power, full * limit, full)
          else
            above = power - depthless
            q = above / (power + F.(1e-15))
            factor = within(q, 1.0).max(limit)
          end
          re_new = within(re * factor, size_of(re))
          im_new = within(im * factor, size_of(im))
          re, im = fft(g, re_new, im_new, 2, block, true)
          re, = fft(g, re, im, 3, block, true, imaginary: false)
          # a pixel is in one block's middle
          at_y, at_x = [p.h, p.w].map { |long| (0...long).map { |i| i / step * block + half + i % step } }
          v = g.pick(g.pick(re, 2, at_y), 3, at_x)
          divide = (0...p.h).map { |y| (0...p.w).map { |x2| window[half + y % step][half + x2 % step] } }
          (v / g.real_plane(divide)).nearest
        end
      end

      # --- fftfilt, the spectrum of a whole plane times a number for each place of it

      # The places that copy_rev gives: the plane, mirrored about its end with its last sample, then towards its start.
      def extend_places(long, size)
        turn = long + (size - long) / 2
        (0...size).map { |at| at < long ? at : at < turn ? 2 * long - at - 1 : size - at }
      end

      # The table that multiplies the spectrum, [down][across].
      def weights(text, w, h, across, down)
        e = Text::Expression.new(text, %w[X Y W H WS HS])
        table = Array.new(down) { Array.new(across, 0.0) }
        env = { "W" => w.to_f, "H" => h.to_f, "WS" => across.to_f, "HS" => down.to_f }
        cache = {}
        used = e.used
        across.times do |x|
          env["X"] = x.to_f
          down.times do |y|
            env["Y"] = y.to_f
            key = [used.include?("X") ? x : 0, used.include?("Y") ? y : 0]
            cache[key] = e.call(env) unless cache.key?(key)
            table[y][x] = cache[key]
          end
        end
        table
      end

      def fftfilt(g, planes, a)
        planes.map do |p|
          across = 1 << p.w.bit_length
          down = 1 << p.h.bit_length
          x = g.real(g.pick(g.pick(p, 2, (0...p.h).to_a), 3, extend_places(p.w, across)))
          zero = g.real_plane(Array.new(p.h) { Array.new(across, 0.0) })
          re, im = fft(g, x, zero, 3, across, false)
          # as av_tx's real transform lays it out: re and im of the frequencies below the half one after the other
          evens = Array.new(across) { |i| i / 2 }
          odd = g.real_cols(Array.new(across) { |i| (i % 2).to_f }, p.h, :float32)
          one_side = g.pick(re, 3, evens) * odd.rsub(1.0)
          data = one_side + g.pick(im, 3, evens) * odd
          data = within(data, size_of(re))
          data = g.pick(data, 2, extend_places(p.h, down))
          zero = g.real_plane(Array.new(down) { Array.new(across, 0.0) })
          vr, vi = fft(g, data, zero, 2, down, false)
          weight = weights(a["weight"], p.w, p.h, across, down)
          # the same layout down; the frequency down/2 is past the places and is not multiplied
          half = down / 2 + 1
          wr = Array.new(half) { |j| j < down / 2 ? weight[2 * j] : Array.new(across, 1.0) }
          wi = Array.new(half) { |j| j < down / 2 ? weight[2 * j + 1] : Array.new(across, 1.0) }
          vr = g.pick(vr, 2, (0...half).to_a)
          vi = g.pick(vi, 2, (0...half).to_a)
          vr *= g.real_plane(wr)
          vi *= g.real_plane(wi)
          dc = Array.new(half) { Array.new(across, 0.0) }
          dc[0][0] = (across * down * a["dc"]).to_f
          vr += g.real_plane(dc)
          # back: the whole spectrum of a real signal from its half
          at = (0...half).to_a + (1..(down / 2 - 1)).to_a.reverse
          sign = [0.0] + [1.0] * (down / 2 - 1) + [0.0] + [-1.0] * (down / 2 - 1)
          re = g.pick(vr, 2, at)
          turned = g.pick(vi, 2, at)
          im = turned * g.real_rows(sign, across, :float32)
          re, = fft(g, re, im, 2, down, true, imaginary: false)
          data = g.pick(re, 2, (0...p.h).to_a)
          # the same across
          half = across / 2
          at = (0...half).to_a + [0] + (1..(half - 1)).to_a.reverse
          keep = g.real_cols(Array.new(across) { |i| at[i] < half && i != half ? 1.0 : 0.0 }, p.h, :float32)
          sign = [0.0] + [1.0] * (half - 1) + [0.0] + [-1.0] * (half - 1)
          re = g.pick(data, 3, at.map { |i| 2 * i }) * keep
          turned = g.pick(data, 3, at.map { |i| 2 * i + 1 })
          im = turned * g.real_cols(sign, p.h, :float32)
          re, = fft(g, re, im, 3, across, true, imaginary: false)
          v = g.pick(re, 3, (0...p.w).to_a) * F.(1.0 / F.(across * down))
          v.nearest
        end
      end

      # --- convolve and xcorrelate, the product of two pictures' spectra

      def transform(g, x, n)
        zero = g.real_plane(Array.new(n) { Array.new(n, 0.0) })
        re, im = fft(g, x, zero, 3, n, false)
        fft(g, re, im, 2, n, false)
      end

      # The sum of the plane's pixels, as an image of one pixel.
      def sums(g, p) = g.pick(g.cumsum(g.pick(g.cumsum(p, 3), 3, [p.w - 1]), 2), 2, [p.h - 1])

      # An image of one pixel, all over h by w.
      def spread_one(g, one, h, w) = g.pick(g.pick(one, 3, [0] * w), 2, [0] * h)

      # (a * (b + noise)) if scale is nil, else a * conj(b) * scale.
      def product(a, b, noise, scale)
        re, im = a
        ire, iim = b
        if scale.nil?
          ire += noise.to_f
        else
          ire, iim = ire * scale.to_f, iim * -scale.to_f
        end
        first = within(ire * re, size_of(ire) * size_of(re))
        one = first - within(iim * im, size_of(iim) * size_of(im))
        second = within(iim * re, size_of(iim) * size_of(re))
        two = second + within(ire * im, size_of(ire) * size_of(im))
        [one, two]
      end

      def back(g, re, im, n)
        re, im = fft(g, re, im, 2, n, true)
        fft(g, re, im, 3, n, true, imaginary: false)[0]
      end

      # The places of a picture in the middle of n places, its edges carried outwards.
      def centred(long, n) = (0...n).map { |i| (i - (n - long) / 2).clamp(0, long - 1) }

      def log2_above(x) = 1 << (x - 1).bit_length

      # planes: the picture, the impulse.
      def convolve(g, planes, a)
        p, q = planes
        n = log2_above([p.w, p.h].max)
        main = g.real(g.pick(g.pick(p, 2, centred(p.h, n)), 3, centred(p.w, n)))
        # the impulse, by the sum of its pixels
        total = g.real(sums(g, q), :float32)
        total = spread_one(g, total.max(1.0), n, n)
        one = g.real_plane(Array.new(n) { Array.new(n, 1.0) })
        k = g.real(g.pick(g.pick(q, 2, centred(q.h, n)), 3, centred(q.w, n)))
        k *= one / total
        k = within(k, 255.0)
        first = transform(g, main, n)
        re, im = product(first, transform(g, k, n), F.(a["noise"]), nil)
        v = back(g, within(re, size_of(re)), within(im, size_of(im)), n)
        # the quarters changed round, then cut off to a byte
        at_y, at_x = [p.h, p.w].map { |long| (0...long).map { |i| (i - long / 2) % n } }
        v = g.pick(g.pick(v, 2, at_y), 3, at_x)
        [(v * F.(1.0 / F.(n * n))).byte]
      end

      # The plane less its mean, over its deviation, in the first corner of n by n.
      def normal(g, p, n)
        wh = p.w * p.h
        total = sums(g, p)
        top = g.div(g.mul(p, p), 256)
        rest = g.sub(g.mul(p, p), g.mul(top, 256))
        rest.lo = 0
        rest.hi = 255 # which their ranges do not tell
        high = g.real(sums(g, top), :float64) * 256.0
        squares = high + g.real(sums(g, rest), :float64)
        mean = g.real(total, :float64) * (1.0 / wh)
        mean_square = squares * (1.0 / wh)
        var = mean_square - mean * mean
        dev = within(var, 255.0**2).max(0.0).sqrt
        mean = spread_one(g, mean, n, n).to(:float32)
        scale = spread_one(g, dev, n, n).max(1e-6).to(:float32)
        at_y, at_x = [p.h, p.w].map { |long| (0...n).map { |i| [i, long - 1].min } }
        inside = g.real_plane(Array.new(n) { |y| Array.new(n) { |x| y < p.h && x < p.w ? 1.0 : 0.0 } })
        x = g.real(g.pick(g.pick(p, 2, at_y), 3, at_x)) - mean
        x = x / scale
        within(x * inside, 1e4)
      end

      # planes: the picture, the other one.
      def xcorrelate(g, planes, _a)
        p, q = planes
        n = log2_above([p.w, p.h].max)
        one = transform(g, normal(g, p, n), n)
        two = transform(g, normal(g, q, n), n)
        scale = F.(1.0 / F.(n * n))
        re, im = product(one, two, 0, scale)
        v = back(g, within(re, size_of(re)), within(im, size_of(im)), n)
        v = g.pick(g.pick(v, 2, (0...p.h).to_a), 3, (0...p.w).to_a)
        [(v * F.(F.(scale * 255.0) * 16.0)).byte]
      end
    end

    { "fftdnoiz" => %w[sigma amount block overlap hard], "fftfilt" => %w[weight dc], "convolve" => %w[noise],
      "xcorrelate" => [] }.each do |name, attrs|
      Nodes.written(name, attrs) { |g, planes, a| FreqOps.public_send(name, g, planes, a) }
    end

    module FFmpeg
      module FreqOptions
        module_function

        def planes(f, o)
          mask = FFmpeg.int_option(o, "planes", 7, 0, 15)
          (0...f.sub.size).select { |p| (mask >> p) & 1 == 1 }
        end

        def fftdnoiz(f, o)
          block = FFmpeg.int_option(o, "block", 32, 8, 256)
          overlap = FFmpeg.float_option(o, "overlap", 0.5, 0.2, 0.8)
          raise Error, "fftdnoiz: a block size that is not a power of 2" if block & (block - 1) != 0

          over = Vision.f32(block * Vision.f32(overlap)).round(half: :even)
          if FFmpeg.int_option(o, "prev", 0, 0, 1) != 0 || FFmpeg.int_option(o, "next", 0, 0, 1) != 0
            raise Error, "fftdnoiz: prev and next are not supported"
          end
          raise Error, "fftdnoiz: only the hanning window" unless %w[hanning hann].include?(o.fetch("window", "hanning"))

          sigma = Vision.f32(FFmpeg.float_option(o, "sigma", 1, 0, 100))
          amount = Vision.f32(FFmpeg.float_option(o, "amount", 1, 0.01, 1))
          hard = FFmpeg.choice(o, "method", "wiener", { "wiener" => 0, "0" => 0, "hard" => 1, "1" => 1 })
          planes(f, o).each do |p|
            h, w = f.size(p)
            step = block - over
            half = over / 2
            if w <= (w + step - 1) / step * step - step + half || w < block || h < block
              raise Error, "fftdnoiz: a plane whose last blocks ffmpeg would read past"
            end

            f.on([p], "fftdnoiz", sigma: sigma, amount: amount, block: block, overlap: over, hard: hard)
          end
          nil
        end

        def fftfilt(f, o)
          raise Error, "fftfilt: eval=frame is not supported" unless %w[init 0].include?(o.fetch("eval", "init"))

          dc = %w[dc_Y dc_U dc_V].map { |k| FFmpeg.int_option(o, k, 0, 0, 1000) }
          weight = %w[weight_Y weight_U weight_V].map { |k| o[k].to_s.empty? ? nil : o[k] }
          weight[0] ||= "1"
          if dc[1] == 0 && dc[2] == 0
            dc[1] = dc[2] = dc[0]
          else
            dc[1], dc[2] = dc[1] != 0 ? dc[1] : dc[2], dc[2] != 0 ? dc[2] : dc[1]
          end
          if !weight[1] && !weight[2]
            weight[1] = weight[2] = weight[0]
          else
            weight[1], weight[2] = weight[1] || weight[2], weight[2] || weight[1]
          end
          weight.each do |text|
            e = Text::Expression.new(text, %w[X Y W H WS HS N])
            raise Error, "fftfilt: a weight that depends on the frame's number" if e.used.include?("N")
          end
          f.sub.size.times do |p|
            h, w = f.size(p)
            raise Error, "fftfilt: a plane of this size" if w * h > 1 << 22 || w < 2 || h < 2

            f.on([p], "fftfilt", weight: weight[p], dc: dc[p])
          end
          nil
        end

        def even(f, name, p)
          h, w = f.size(p)
          return unless w.odd? || h.odd? || [w, h].max < 2 || [w, h].max > 2048

          raise Error, "#{name}: planes of #{w}x#{h}; only of even sizes to 2048"
        end

        def convolve(fs, o)
          FFmpeg.alike(fs)
          raise Error, "convolve: only impulse=all" unless %w[all 1].include?(o.fetch("impulse", "all"))

          noise = Vision.f32(FFmpeg.float_option(o, "noise", 0.0000001, 0, 1))
          planes(fs[0], o).each do |p|
            even(fs[0], "convolve", p)
            fs[0].on([p], "convolve", others: fs[1..], noise: noise)
          end
          fs[0]
        end

        def xcorrelate(fs, o)
          a, b = fs
          FFmpeg.alike(fs, size: false)
          unless b.w < a.w && b.h < a.h
            raise Error, "xcorrelate: ffmpeg wants a second input that is narrower and lower than the first"
          end
          raise Error, "xcorrelate: only secondary=all" unless %w[all 1].include?(o.fetch("secondary", "all"))

          planes(a, o).each do |p|
            raise Error, "xcorrelate: a plane of this size" if a.size(p).max < 2 || a.size(p).max > 2048

            fs[0].on([p], "xcorrelate", others: fs[1..])
          end
          a
        end
      end

      truncated = [*PLANAR, *YUVA, "gbrap"]
      filter("fftdnoiz", truncated, %w[sigma amount block overlap method prev next planes window],
             &one { |f, o| FreqOptions.fftdnoiz(f, o) })
      filter("fftfilt", %w[gray yuv420p yuv422p yuv444p], %w[dc_Y dc_U dc_V weight_Y weight_U weight_V eval],
             &one { |f, o| FreqOptions.fftfilt(f, o) })
      filter("convolve", truncated, %w[planes impulse noise]) { |fs, o| FreqOptions.convolve(fs, o) }
      filter("xcorrelate", truncated, %w[planes secondary]) { |fs, o| FreqOptions.xcorrelate(fs, o) }
    end
  end
end
