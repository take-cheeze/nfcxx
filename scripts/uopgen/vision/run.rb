# frozen_string_literal: true
# Runs an ffmpeg command with its filters as a compiled ONNX model; ffmpeg decodes and encodes,
# the model is in the middle. docs/notes/uop-vision-ruby.md
#
#     run.rb [--ffmpeg FFMPEG] [--threads N] [--save MODEL.onnx] [--dry-run] [-v] 'ffmpeg -i in.mp4 -vf unsharp out.mp4'
require "open3"
require "shellwords"
require "tmpdir"
require "etc"
require_relative "../vision"
require_relative "load"
require_relative "view"
require_relative "probe"
require_relative "reports"

module UopGen
  module Vision
    # Known to the front end, but they change times or streams in a way that a pipe does not carry
    class Job
      REFUSED = %w[ss to r map loop stream_loop fps_mode vsync noautorotate re].freeze
      FILTERS = %w[vf filter:v filter:v:0 filter_complex lavfi s video_size s:v pix_fmt pixel_format sws_flags].freeze
      MATRIX = { "bt709" => "bt709", "smpte170m" => "bt601", "bt470bg" => "bt601", "fcc" => "fcc", "smpte240m" => "smpte240m",
                 "bt2020nc" => "bt2020", "bt2020c" => "bt2020" }.freeze
      PADDED = %w[bgr0 rgb0 0rgb 0bgr].freeze

      def self.join(args) = args.map { |a| Shellwords.escape(a) }.join(" ")

      # -> [program, [[options before an -i, input]], options behind the last one, output]
      def self.split(command)
        args = command.is_a?(String) ? Shellwords.split(command) : command.to_a.dup
        program = !args.empty? && %r{(^|/)ffmpeg[^/]*$}.match?(args[0]) ? args.shift : "ffmpeg"
        inputs = []
        now = []
        out = nil
        i = 0
        while i < args.size
          a = args[i]
          name = a.start_with?("-") && a != "-" ? a[1..] : nil
          if name.nil?
            out = a
            i += 1
            next
          end
          raise Error, "#{a}: the times or the streams of the output would not be those of the input" if REFUSED.include?(name)

          n = FFmpeg::SWITCHES.include?(name) ? 1 : 2
          if name == "i"
            inputs << [now, args[i + 1]]
            now = []
          else
            now.concat(args[i, n])
          end
          i += n
        end
        [program, inputs, now, out]
      end

      # Options without those of these names, and their values.
      def self.without(args, names)
        out = []
        i = 0
        while i < args.size
          n = FFmpeg::SWITCHES.include?(args[i][1..]) ? 1 : 2
          out.concat(args[i, n]) unless names.include?(args[i][1..])
          i += n
        end
        out
      end

      # What ffmpeg prints of a stream of video.
      class Video
        attr_reader :fmt, :w, :h, :sar, :range, :field, :colour, :full, :default, :planar

        def initialize(line)
          m = /Video: \S+.*?, (\w+)(?:\(((?:[^()]|\([^)]*\))*)\))?, (\d+)x(\d+)(?: \[SAR (\d+:\d+))?/.match(line)
          raise Error, "the line '#{line.strip}' is not understood" unless m

          @fmt, @w, @h, @sar = m[1], m[3].to_i, m[4].to_i, m[5]
          @range = @field = nil
          @colour = [nil] * 3 # matrix, primaries, transfer
          (m[2] || "").split(", ").each do |word|
            if %w[tv pc].include?(word)
              @range = word
            elsif ["top first", "bottom first", "top coded first (swapped)", "bottom coded first (swapped)"].include?(word)
              @field = word.start_with?("top") ? "tff" : "bff"
            elsif !word.empty? && word != "progressive"
              parts = word.split("/")
              @colour = (parts.size == 3 ? parts : parts * 3).map { |p| p == "unknown" ? nil : p }
            end
          end
          @full = { nil => nil, "pc" => true, "tv" => false }[@range]
          @default = line.include?("(default)")
          # yuvj420p is yuv420p of the full range; the packed ones with an unused byte are converted without loss by ffmpeg itself
          @planar = PADDED.include?(@fmt) ? "gbrp" : @fmt.sub("yuvj", "yuv")
        end

        # The filters that mark frames like these.
        def marks
          p = range ? ["range=#{range}"] : []
          p += %w[colorspace color_primaries color_trc].zip(colour).filter_map { |k, v| "#{k}=#{v}" if v }
          p << "field_mode=#{field || 'prog'}"
          (sar ? ["setsar=#{sar.sub(':', '/')}:max=#{2**31 - 1}"] : []) + ["setparams=#{p.join(':')}"]
        end
      end

      # What ffmpeg says of one frame: [the streams that are taken from the input, the video of the output].
      def self.ask(cmd)
        _, log, status = Open3.capture3(*cmd, stdin_data: "", binmode: true)
        log = log.force_encoding("UTF-8").scrub
        raise Error, "#{join(cmd)}:\n#{log[-1500..] || log}" unless status.success? && log.include?("Output #0")

        where = log.scan(/^  Stream #(\d+):(\d+)(?:\[\w+\])?(?:\(\w+\))?(?: \([^)]*\))? -> (?:#0:(\d+))?/)
        line = log[log.index("Output #0")..].lines.find { |s| s.include?("Video:") }
        raise Error, "the output has no video" unless line

        [where.map { |k, s, to| [k.to_i, s.to_i, to.to_s] }, Video.new(line)]
      end

      attr_reader :model, :window, :decodes, :encode, :said, :out

      def initialize(command, ffmpeg = nil)
        c = FFmpeg.parse_command(command)
        program, inputs, after, @out = Job.split(command)
        @ffmpeg = ffmpeg || program
        quiet = %w[v loglevel]
        mine = %w[y n hide_banner nostdin stats nostats]
        @flags = %w[-y -n].select { |f| [*inputs.flat_map { |o, _| o }, *after].include?(f) }
        inputs = inputs.map { |o, source| [Job.without(o, quiet + mine), source] }
        @input = inputs.flat_map { |o, source| [*o, "-i", source] }
        @options = Job.without(after, quiet + mine + FILTERS)
        run = [@ffmpeg, "-hide_banner", "-nostdin", "-v", "info"]
        where = want = nil
        Dir.mktmpdir do |dir|
          name = File.join(dir, @out != "-" ? File.basename(@out) : "out")
          keep = Job.without(after, quiet + %w[y n])
          raise Error, "the output #{@out}: only a file, or -" if name.include?("%") || /\A\w+:/.match?(@out)

          where, want = Job.ask([*run, "-y", *@input, *keep, "-frames:v", "1", name])
        end
        @want = want
        steps = c[:graph].empty? ? [] : Text.link(c[:graph], FFmpeg.method(:pads))[0]
        pads = steps.flat_map { |st| st[2] }.select { |i| i.nil? || i.to_s.start_with?("#") }.map { |i| (i || "#0").to_s[1..].to_i }.uniq.sort
        raise Error, "the filters read no video: give a source as an input, with -f lavfi -i" if !steps.empty? && pads.empty?

        if pads.size < 2 # the video that ffmpeg takes by itself, which may be of any input
          video = where.find { |_, _, to| ["", "0"].include?(to) }
          raise Error, "the video is not the first stream of the output" unless video

          videos = [video[0, 2]]
        else
          videos = (0..pads.max).map { |pad| where.find { |k, _, to| k == pad && to == "" }&.first(2) }
          if videos.any?(&:nil?) || videos.map(&:first) != pads
            raise Error, "the filters read the videos of the inputs from the first one on, one of each"
          end
        end
        others = where.map { |k, s, _| [k, s] }.reject { |x| videos.include?(x) }
        haves = []
        timings = []
        pick = nil
        videos.each do |k, s|
          pick = ["-map", "#{k}:#{s}"]
          haves << Job.ask([*run, *@input, *pick, "-frames:v", "1", "-c:v", "rawvideo", "-f", "null", "-"])[1]
          timings << rate_of(pick, [*inputs[k][0], inputs[k][1]])
        end
        @have = have = haves[0]
        rate_text, timing = timings[0]
        timings[1..].each { |_, t| raise Error, "the videos are not of one rate and time base" if t && t != timing }
        raw = ->(h) { PADDED.include?(h.fmt) ? ["-pix_fmt", h.planar] : [] }
        @decodes = videos.zip(haves).map do |(k, s), h|
          [@ffmpeg, "-v", "error", "-nostdin", *@input, "-map", "#{k}:#{s}", "-c:v", "rawvideo", *raw.(h), "-fps_mode",
           "passthrough", "-f", "rawvideo", "pipe:1"]
        end
        @decode = [@ffmpeg, "-v", "error", "-nostdin", *@input, *pick, "-c:v", "rawvideo", *raw.(have), "-fps_mode",
                   "passthrough", "-f", "rawvideo", "pipe:1"]
        behind = c[:after] + (PADDED.include?(want.fmt) ? [] : [["format", want.planar]])
        haves.each do |h|
          unless FFmpeg::FORMATS.key?(h.planar) && FFmpeg::FORMATS.key?(want.planar)
            raise Error, "from #{h.fmt} to #{want.fmt}: there are #{FFmpeg::FORMATS.keys.join(', ')}"
          end
        end
        # Which of the frames are marked as interlaced, only the decoder knows
        like = FFmpeg.probe(@ffmpeg)
        rest = haves.drop(1).map do |h|
          { w: h.w, h: h.h, fmt: h.planar, full: h.full, matrix: MATRIX[h.colour[0]], field: h.field ? "?" : nil }
        end
        make = lambda do |edge = []|
          FFmpeg.filters(c[:graph], have.w, have.h, have.planar, like: like, after: behind, flags: c[:flags], full: have.full,
                                                                 matrix: MATRIX[have.colour[0]], field: have.field ? "?" : nil,
                                                                 timing: timing, others: rest, edge: edge)
        end
        frames = make.()
        frame = frames.is_a?(Array) ? frames[0] : frames
        if frames.is_a?(Array) && frames.map(&:field).uniq.size > 1
          raise Error, "frames that are not all marked with the same field order"
        end

        scales = -> { frame.nodes.any? { |n| n.op_type == "scale" } }
        if "#{have.fmt}#{want.fmt}".include?("yuvj") && (have.fmt[0, 4] != want.fmt[0, 4] || scales.())
          raise Error, "a conversion from #{have.fmt} to #{want.fmt}"
        end

        names = Text.parse_graph(c[:graph]).flat_map { |chain| chain.map { |f| f[0] } } + behind.map(&:first)
        last = names.each_with_index.to_h
        if names.include?("delogo") && ![nil, "0:1", "1:1"].include?(have.sar)
          raise Error, "delogo of pixels of the shape #{have.sar}"
        end
        raise Error, "interleave: its frames keep their times, two at one time" if names.include?("interleave")
        if names.include?("untile")
          raise Error, "untile: ffmpeg says of each of its frames that it is there as long as the whole one was"
        end
        raise Error, "a conversion from #{have.fmt}" if haves.any? { |h| PADDED.include?(h.fmt) } && scales.()
        if PADDED.include?(want.fmt) && (!FFmpeg::RGB.include?(frame.fmt) || last.fetch("scale", -1) > last.fetch("format", -1))
          raise Error, "a conversion to #{want.fmt}: end the filters with format=gbrp"
        end
        unless [frame.w, frame.h] == [want.w, want.h]
          raise Error, "the model's frames are #{frame.w}x#{frame.h}, those of ffmpeg #{want.w}x#{want.h}"
        end

        @model = FFmpeg.frame_model(frames)
        @edge = ->(edge) { FFmpeg.frame_model(make.(edge)) } # the model for the first or the last frames
        @window = w = FFmpeg.window(@model)
        cut = @options.find { |a| %w[-t -to -frames -frames:v -vframes -fs].include?(a) }
        if cut && !Reports.new(@model.meta["report"]).empty?
          raise Error, "#{cut}: what a measuring filter prints is of the frames that ffmpeg gives it, which may be more than the output has"
        end

        views = w[:view].map { |op| op.split(":", -1) }
        fps = views.find { |v| v[0] == "fps" }
        given = fps ? Rational(fps[5].to_i, fps[6].to_i) : Rational(rate_text)
        cycle = w[:view].find { |v| v.start_with?("decimate:") }&.then { |v| v.split(":")[1].to_i }
        given *= Rational(cycle - 1, cycle) if cycle && cycle != 0
        rate = given * w[:after].size / w[:step][0]
        trimmed = 0
        gaps = false # trim keeps the times of the frames, select leaves gaps between them; setpts undoes it
        views.each do |name, *args|
          case name
          when "trim" then trimmed += args[0].to_i
          when "select", "mpdecimate", "thumbnail" then gaps = true
          when "setpts"
            trimmed = 0
            gaps &&= args[0] != "count"
          end
        end
        still = @out.downcase.end_with?(".png", ".ppm", ".bmp") &&
                @options.each_cons(2).any? { |a, b| %w[-frames:v -vframes].include?(a) && b == "1" }
        if gaps && !(still && w[:view].any? { |v| v.start_with?("thumbnail:") }) # one picture has no times
          raise Error, "select: its frames keep their times, which need not be equal ones (setpts=N/FRAME_RATE/TB)"
        end

        start = (w[:first][0] + w[:late][0] + trimmed) / given
        # its times begin at the first frame that stays, rounded to one of its own
        start += 1 / given if cycle && cycle != 0 && first_kept(w[:view]) != 0
        pipe = ["-f", "rawvideo", "-pix_fmt", PADDED.include?(want.fmt) ? frame.fmt : want.fmt, "-s", "#{want.w}x#{want.h}",
                "-framerate", "#{rate.numerator}/#{rate.denominator}",
                *(start == 0 ? [] : ["-itsoffset", format("%.9f", start.to_f)]), "-i", "pipe:0"]
        # The model's video is input 0 here, so the command's inputs are one further on. Chapters come from the first
        # input that has them, unless the command has one: then the pipe has none
        maps = ["-map", "0:v:0", *others.flat_map { |k, s| ["-map", "#{k + 1}:#{s}"] }, "-map_metadata", "1",
                *(inputs.size == 1 ? ["-map_chapters", "1"] : []),
                *(videos.size == 1 ? ["-map_metadata:s:0", "#{videos[0][0] + 1}:s:#{videos[0][1]}"] : []),
                "-disposition:0", want.default ? "default" : "0"]
        @encode = [@ffmpeg, "-v", "error", *@flags, *pipe, *@input, *maps, "-vf", want.marks.join(","), *@options, @out]
        @shapes = haves.map { |h| FFmpeg::Frame.new(h.planar, h.w, h.h).shape }
      end

      # The number of the first frame that decimate keeps, which is 0 or 1: what it decides about its first frames.
      def first_kept(view)
        cycle = view[0].split(":")[1].to_i
        shape = FFmpeg::Frame.new(@have.planar, @have.w, @have.h).shape
        data, err, status = Open3.capture3(*@decode[0...-1], "-frames:v", cycle.to_s, "pipe:1", stdin_data: "", binmode: true)
        size = shape.sum { |s| s.inject(:*) }
        raise Error, "the first frames: #{err[-500..] || err}" unless status.success? && !data.empty? && data.bytesize % size == 0

        frames = (0...data.bytesize).step(size).map do |at|
          shape.map do |h, w, c = 1|
            plane = [data.byteslice(at, h * w * c), h, w, c]
            at += h * w * c
            plane
          end
        end
        _, source = FFmpeg.view_of(view[0, 1], ->(i) { [frames.size, i + 1].min }, ->(j) { frames[j] })
        source.(0)
      end

      # [the type of the picture, whether it is a key frame] of each frame of the first video, which only the decoder knows.
      def types
        at = @decode.index("-c:v")
        _, err, status = Open3.capture3(@ffmpeg, "-v", "info", *@decode[3...at], "-vf", "showinfo=checksum=0", "-fps_mode",
                                        "passthrough", "-f", "null", "-", stdin_data: "", binmode: true)
        found = err.scan(/\] n: *\d+ .*?iskey:(\d) type:(.)/).map { |key, type| [type, key == "1"] }
        raise Error, "the types of the pictures: #{err[-500..] || err}" unless status.success? && !found.empty?

        found
      end

      # [the frame rate as a fraction's text, [ticks of the time base per frame, ticks per second]], or Error if the frames do
      # not have one.
      def rate_of(pick, source)
        endless = source.include?("lavfi") || source.include?("rawvideo")
        out, err, status = Open3.capture3(@ffmpeg, "-v", "error", "-nostdin", *@input, *pick, "-c", "copy",
                                          *(endless ? ["-frames:v", "3"] : []), "-f", "framecrc", "-", stdin_data: "")
        base = %r{^#tb 0: (\d+)/(\d+)}.match(out)
        pts = out.lines.reject { |s| s.start_with?("#") || s.strip.empty? }.map { |s| s.split(",")[2].to_i }.sort
        raise Error, "the times of the frames: #{err[-500..] || err}" unless status.success? && base && !pts.empty?

        step = pts.size > 1 ? pts[1] - pts[0] : 0
        if pts[0] != 0 || (pts.size > 1 && (step < 1 || pts.each_cons(2).any? { |a, b| b - a != step }))
          raise Error, "the frames are not at equal times from 0 on"
        end
        return ["25", nil] if step == 0

        ["#{base[2]}/#{base[1].to_i * step}", [step, Rational(base[2].to_i, base[1].to_i)]]
      end

      # A frame's memory, as rawvideo has it, and where its planes are in it.
      Held = Struct.new(:memory, :size, :planes) # planes: [offset, height, width, channels]
      class Held
        def self.of(shape, unit)
          at = 0
          planes = shape.map do |h, w, c = 1|
            one = [at, h, w, c]
            at += h * w * c * unit
            one
          end
          new(Host.memory(at), at, planes)
        end

        def addresses = planes.map { |at, *| memory.to_i + at }

        # for Content: the planes' bytes
        def pixels = planes.map { |at, h, w, c| [memory[at, h * w * c], h, w, c] }
      end

      # The frames of the video that are still needed, by their numbers. The memory of the others is used again.
      class Store
        def initialize(shape, unit)
          @shape, @unit = shape, unit
          @frames, @users, @spare, @kept, @lock = {}, {}, [], 0, Mutex.new
        end

        def new_frame(n)
          @lock.synchronize do
            f = @frames[n] = @spare.pop || Held.of(@shape, @unit)
            @users[n] = 0
            f
          end
        end

        def planes(n) = @lock.synchronize { @frames[n] }.pixels

        # Nothing will ask for this frame.
        def release(n)
          @lock.synchronize { @spare << @frames.delete(n) if @frames.key?(n) && @users[n] == 0 }
        end

        def use(numbers)
          @lock.synchronize do
            numbers.each { |n| @users[n] += 1 }
            numbers.map { |n| @frames[n] }
          end
        end

        def done(numbers)
          @lock.synchronize do
            numbers.each { |n| @users[n] -= 1 }
            sweep
          end
        end

        # The reader will not ask for frames before this one any more.
        def drop(below)
          @lock.synchronize do
            @kept = below
            sweep
          end
        end

        private

        def sweep
          @frames.keys.each { |n| @spare << @frames.delete(n) if n < @kept && @users[n] == 0 }
        end
      end

      # The frames of several videos: a Store for each, and the numbers are [video, number].
      class Stores
        def initialize(stores) = @stores = stores
        def use(numbers) = numbers.map { |k, i| @stores[k].use([i])[0] }
        def done(numbers) = numbers.each { |k, i| @stores[k].done([i]) }
        def planes(_n) = raise(Error, "no filter that reads pixels goes with several videos")
        def release(_n) = nil
      end

      def self.wide(io)
        io.fcntl(1031, 1 << 20) # F_SETPIPE_SZ
      rescue SystemCallError, NotImplementedError
        nil # only slower
      end

      # Decodes, filters and encodes at the same time -> [frames, seconds, seconds of all threads in the model]. Each thread
      # has a frame of its own.
      def run(threads = nil)
        threads ||= Etc.nprocessors
        kernels = { [] => Host.load(@model, 1) }
        @window[:edges].each { |e| kernels[[e]] = Host.load(@edge.([e]), 1) }
        making = Mutex.new
        first = kernels[[]]
        inputs = first.inputs
        outputs = first.outputs
        unit = first.float ? 4 : 1 # float frames (gbrpf32le) stay float32 all the way
        # what goes from each frame to the next one: the last inputs and outputs. The frames are then filtered one by one
        kept = @window[:state][0]
        states = [inputs.last(kept), inputs.last(kept)].map do |shapes|
          shapes.map { |s| Host.memory(s.inject(:*)) }
        end
        state_sizes = inputs.last(kept).map { |s| s.inject(:*) }
        outputs = outputs[0...(outputs.size - kept)]
        rows = nil
        if kept > 0
          kernels = kernels.transform_values { |v| v.twin(threads) } # the rows of one frame at the same time
          rows = threads
          threads = 1
        end
        results = @window[:after].size
        size = Held.of(outputs, unit).size / results # of one result
        reports = Reports.new(@model.meta["report"])
        typed = reports.typed
        unless typed.empty?
          found = types # not `got`: the threads below each have their own of that name
          typed.each { |r| r.types = found }
        end
        sync = !@window[:sync].empty?
        sources = FFmpeg.drawn(@model) # the frames of sources that move, which are drawn one after the other
        planes_drawn = @model.graph.inputs.count { |i| i.name.start_with?("d") }
        counts = if sync
                   @shapes.map(&:size)
                 else
                   [(inputs.size - kept - @window[:numbered].size - planes_drawn) / @window[:frames].size]
                 end
        at = 0
        stores = counts.map do |c|
          at += c
          Store.new(inputs[(at - c)...at], unit)
        end
        store = sync ? Stores.new(stores) : stores[0]

        start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        spent = Array.new(threads, 0.0)
        decoders = @decodes.map do |d|
          r, w = IO.pipe(binmode: true)
          pid = Process.spawn(*d, out: w)
          w.close
          Job.wide(r)
          [pid, r]
        end
        er, ew = IO.pipe(binmode: true)
        encoder = Process.spawn(*@encode, in: er)
        er.close
        ew.sync = true
        Job.wide(ew)

        ready = Thread::Queue.new
        free = Thread::Queue.new
        room = Thread::Queue.new # for what is in `ready`: the decoder is not to run ahead
        (threads + 1).times { room << true }
        done = Thread::Queue.new # [number, result]
        stop = false
        errors = []
        (threads + 2).times { free << Held.of(outputs, unit) }
        finished = [false] * decoders.size # read to their ends

        reader = lambda do |k, into|
          n = 0 # frames that were read
          ended = false
          lambda do |i|
            while n <= i && !ended
              f = into.new_frame(n)
              got = fill(decoders[k][1], f)
              ended = got != f.size
              finished[k] = ended
              raise Error, "the decoder's last frame has #{got} of #{f.size} bytes" if ended && got > 0 && !stop

              n += 1 unless ended
            end
            [n, i + 1].min
          end
        end

        read = lambda do
          readers = stores.each_with_index.map { |s, k| reader.(k, s) }
          have = readers[0]
          m = 0
          seen = -1
          hand = lambda do |numbers, count, edges|
            room.pop
            break false if stop

            extra = sources.flat_map { |s| s.next } # result m is of frame m: no filter over time goes with them
            ready << [m, [numbers, store.use(numbers), extra + numbers.counted, count, edges]]
            m += 1
            if sync # each video only goes forward
              numbers.each { |k, i| stores[k].drop(i) }
              next true
            end
            w = @window
            needed = w[:first][0] + m * w[:step][0] + w[:frames].min
            # what keeps frames by their content is first, and its choices only go forward
            by_content = w[:view].any? { |v| Chosen::NAMES.include?(v.split(":")[0]) }
            below = by_content ? numbers.min : FFmpeg.keeps(w[:view], [0, needed].max)
            store.drop([below, seen + 1 - w[:end][0]].min)
            true
          end
          # how many frames were read so far, as the reader counts them
          counting = lambda do |i|
            got = have.(i)
            seen = [seen, got - 1].max
            got
          end
          begin
            groups = if sync
                       FFmpeg.enum_for(:synced, @model, readers)
                     else
                       FFmpeg.enum_for(:groups, @model, counting, ->(j) { store.planes(j) }, ->(j) { store.release(j) })
                     end
            groups.each { |numbers, count, edges| break unless hand.(numbers, count, edges) }
          ensure
            threads.times { ready << [m, nil] }
          end
        end

        work = lambda do |i|
          own = kept > 0 ? kernels.dup : kernels.transform_values(&:twin)
          until stop
            g = free.pop # first: so the frame whose turn it is always has memory for its result
            n, group = ready.pop
            unless group.nil?
              room << true
              numbers, planes, extra, count, edges = group
              unless own.key?(edges) # of a video so short that its first frame is its last one
                making.synchronize { own[edges] = Host.load(@edge.(edges), kept > 0 ? rows : 1) }
              end
              t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
              held = extra.map { |s| Host.memory(s.bytesize).tap { |p| p[0, s.bytesize] = s } }
              ins = planes.flat_map(&:addresses) + held + states[0]
              own[edges].call_at(ins, g.addresses + states[1])
              if kept > 0
                states.reverse!
                # there are states, so the frames come one after the other
                reports.frame(states[0].zip(state_sizes).map { |p, len| p[0, len] }) unless reports.empty?
              end
              spent[i] += Process.clock_gettime(Process::CLOCK_MONOTONIC) - t
              store.done(numbers)
            end
            done << (group.nil? ? [n, nil] : [n, [g, count]])
            return if group.nil?
          end
        end

        guard = lambda do |f, *args|
          f.(*args)
        rescue StandardError => e
          errors << e
          stop = true
          done << nil
          threads.times { ready << [0, nil] }
          (threads + 1).times { room << true }
        end
        workers = [Thread.new { guard.(read) }] + Array.new(threads) { |i| Thread.new { guard.(work, i) } }

        turn = frames = 0
        waiting = {}
        begin
          loop do
            until waiting.key?(turn) || !errors.empty?
              got = done.pop
              waiting[got[0]] = got[1] if got
            end
            break unless errors.empty?

            got = waiting.delete(turn)
            break if got.nil?

            g, count = got
            ew.write(g.memory[0, count * size])
            turn += 1
            frames += count
            free << g
          end
        rescue Errno::EPIPE # it has what it wants (-t, -frames:v), or it failed: its exit code says so
          stop = true
        end
        early = stop
        if early
          decoders.each { |pid, _| signal(pid) }
          (threads + 1).times { room << true }
          threads.times { free << Held.of(outputs, unit) }
          threads.times { ready << [turn, nil] }
        end
        begin
          ew.close
        rescue Errno::EPIPE
          nil
        end
        workers.each(&:join)
        decoders.zip(finished).each do |(pid, r), whole|
          signal(pid) if sync && !whole # another video ended first
          r.close
        end
        codes = decoders.map { |pid, _| Process.wait2(pid)[1] }
        code = Process.wait2(encoder)[1]
        raise errors[0] unless errors.empty?
        if !code.success? || (!early && codes.zip(finished).any? { |c, whole| !c.success? && (whole || !sync) })
          raise Error, "ffmpeg failed: decoder #{codes.map(&:exitstatus)}, encoder #{code.exitstatus}"
        end

        @said = reports.finish # what ffmpeg prints of the measuring filters
        [frames, Process.clock_gettime(Process::CLOCK_MONOTONIC) - start, spent.sum]
      end

      private

      def signal(pid)
        Process.kill(:KILL, pid)
      rescue Errno::ESRCH
        nil
      end

      # Reads a frame into its memory -> how many of its bytes there were.
      def fill(io, frame)
        data = io.read(frame.size)
        return 0 if data.nil?

        frame.memory[0, data.bytesize] = data
        data.bytesize
      end
    end
  end
end

if $PROGRAM_NAME == __FILE__
  require "optparse"
  ffmpeg = threads = save = nil
  dry = verbose = false
  begin
    OptionParser.new do |o|
      o.banner = "usage: run.rb [options] COMMAND"
      o.on("--ffmpeg FFMPEG") { |v| ffmpeg = v }
      o.on("--threads N", Integer) { |v| threads = v }
      o.on("--save MODEL.onnx") { |v| save = v }
      o.on("--dry-run") { dry = true }
      o.on("-v") { verbose = true }
    end.order!
    ARGV.shift if ARGV[0] == "--"
    abort "usage: run.rb [options] COMMAND" if ARGV.empty?
    job = UopGen::Vision::Job.new(ARGV.size == 1 ? ARGV[0] : ARGV.dup, ffmpeg)
    File.binwrite(save, UopGen::Vision::Onnx.serialize(job.model)) if save
    if dry
      decode = job.decodes.map { |d| UopGen::Vision::Job.join(d) }.join(" |\n")
      puts "#{decode} |\n  the model |\n  #{UopGen::Vision::Job.join(job.encode)}"
      exit
    end
    frames, seconds, model = job.run(threads)
    job.said.each { |line| $stderr.puts line }
    $stderr.puts format("%d frames in %.2f s (%.1f per second), %.2f s of all threads in the model", frames, seconds, frames / seconds, model) if verbose
  rescue UopGen::Vision::Error, Errno::ENOENT => e
    abort "run.rb: #{e.message}"
  end
end
