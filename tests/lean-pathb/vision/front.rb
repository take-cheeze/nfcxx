#!/usr/bin/env ruby
# frozen_string_literal: false
# The front ends in Ruby (scripts/uopgen/vision: FFmpeg.to_model, OpenCV.trace) against the programs they stand for, and the
# code of scripts/uopgen/targets/host_image.rb against ONNX Runtime. Every pixel must be equal. ONNX Runtime and OpenCV are
# run by peer.py, through peer.rb.
#
#     front.rb [commands] [opencv] [code]     (default: all; FFMPEG=PATH is the ffmpeg to compare with, ONLY=REGEX the commands,
#                                             KEEP=FOLDER keeps the compiled code for the next run, JOBS=N processes)
#
# commands: the model of an ffmpeg command, against ffmpeg running that command. opencv: a function traced by OpenCV, against
# the same function with cv2. Both by ONNX Runtime and by generated code. code: every filter of check.rb and random chains,
# compiled for this machine, for AVX2 and for plain x86-64 (the tables and transpositions differ), on 1 to 5 threads.
require "digest"
require "etc"
require "fileutils"
require "open3"
require "set"
require "tmpdir"
require_relative "peer"
require_relative "../../../scripts/uopgen/vision/cv"
require_relative "../../../scripts/uopgen/vision/probe"
require_relative "../../../scripts/uopgen/vision/nodes"

V = UopGen::Vision
HERE = __dir__
FFMPEG = ENV.fetch("FFMPEG", "ffmpeg")

# Python's random.Random for a seed: the same cases as the Python test had. MT19937, seeded by its init_by_array.
class PyRandom
  def initialize(seed)
    key = []
    loop do
      key << (seed & 0xffffffff)
      seed >>= 32
      break if seed.zero?
    end
    mt = [19_650_218]
    (1...624).each { |i| mt << ((1_812_433_253 * (mt[i - 1] ^ (mt[i - 1] >> 30)) + i) & 0xffffffff) }
    i, j = 1, 0
    step = lambda do
      i += 1
      next if i < 624

      mt[0] = mt[623]
      i = 1
    end
    [624, key.size].max.times do
      mt[i] = ((mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1_664_525)) + key[j] + j) & 0xffffffff
      step.()
      j = (j + 1) % key.size
    end
    623.times do
      mt[i] = ((mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1_566_083_941)) - i) & 0xffffffff
      step.()
    end
    mt[0] = 0x80000000
    @mt, @i = mt, 624
  end

  def word
    if @i == 624
      624.times do |k|
        y = (@mt[k] & 0x80000000) | (@mt[(k + 1) % 624] & 0x7fffffff)
        @mt[k] = @mt[(k + 397) % 624] ^ (y >> 1) ^ (y.odd? ? 0x9908b0df : 0)
      end
      @i = 0
    end
    y = @mt[@i]
    @i += 1
    y ^= y >> 11
    y ^= (y << 7) & 0x9d2c5680
    y ^= (y << 15) & 0xefc60000
    y ^ (y >> 18)
  end

  def random = ((word >> 5) * 67_108_864 + (word >> 6)) / 9_007_199_254_740_992.0

  def below(n)
    k = n.bit_length
    loop do
      v = word >> (32 - k)
      return v if v < n
    end
  end

  def randrange(n) = below(n)
  def randint(a, b) = a + below(b - a + 1)
  def choice(seq) = seq[below(seq.size)]
  def uniform(a, b) = a + (b - a) * random
  def choices(seq, k:) = Array.new(k) { seq[(random * seq.size).floor] }

  def sample(seq, k)
    pool = seq.to_a.dup
    n = pool.size
    setsize = 21
    setsize += 4**Math.log(k * 3, 4).ceil if k > 5
    if n <= setsize
      Array.new(k) do |i|
        j = below(n - i)
        got = pool[j]
        pool[j] = pool[n - i - 1]
        got
      end
    else
      seen = {}
      Array.new(k) do
        j = below(n)
        j = below(n) while seen[j]
        seen[j] = true
        pool[j]
      end
    end
  end
end

# An array as peer.rb has it, with what the functions of the opencv part use of NumPy's.
class Arr < Peer::Array_
  def self.of(a) = new(a.dtype, a.shape, a.bytes)
  def self.u8(shape, values) = new("uint8", shape, values.pack("C*"))

  def size = shape.inject(1, :*)
  def width = dtype == "uint8" ? 1 : 4
  def ~ = Arr.new(dtype, shape, bytes.unpack("C*").map { |v| 255 - v }.pack("C*"))

  # a[rows, columns] of an image of one or three channels
  def [](rows, cols = nil)
    h, w, c = shape
    c ||= 1
    ys, xs = [rows, cols].zip([h, w]).map { |k, n| k.nil? ? (0...n).to_a : (0...n).to_a[k] }
    picked = +"".b
    ys.each do |y|
      row = bytes.byteslice(y * w * c, w * c)
      xs.each { |x| picked << row.byteslice(x * c, c) }
    end
    Arr.new(dtype, [ys.size, xs.size, *(shape[2] ? [c] : [])], picked)
  end

  def channel(c)
    h, w, n = shape
    Arr.new(dtype, [h, w], (0...h * w).map { |i| bytes.getbyte(i * n + c) }.pack("C*"))
  end

  def T
    h, w = shape
    Arr.new(dtype, [w, h], bytes.unpack("C*").each_slice(w).to_a.transpose.flatten.pack("C*"))
  end
end

# A Peer in each process, whose files of arguments are removed when they are used.
class CleanPeer < Peer
  def run(...) = super.tap { swept }
  def cv(...) = super.tap { swept }

  private

  def swept = Dir[File.join(@dir, "in*")].each { |f| File.delete(f) }
end

PEERS = {}
def peer = PEERS[Process.pid] ||= CleanPeer.new

$count = $bad = 0

def expect(name, ok, why = "")
  $count += 1
  return if ok

  $bad += 1
  puts "FAIL #{name[0, 400]} #{why}"
  $stdout.flush
end

def refused(name, error = V::Error)
  yield
  expect(name, false, "is accepted")
rescue error
  expect(name, true)
rescue StandardError => e
  expect(name, false, "#{e.class}: #{e.message[0, 200]}")
end

# Host.build that keeps what it makes in the folder KEEP: the C compiler is most of the time of these tests.
if ENV["KEEP"]
  FileUtils.mkdir_p(ENV["KEEP"])
  cpu = File.foreach("/proc/cpuinfo").find { |l| l.start_with?("flags", "Features") }.to_s
  V::Host.singleton_class.prepend(Module.new do
    define_method(:build) do |source, out, flags = V::Host::FLAGS|
      key = File.join(ENV["KEEP"], Digest::SHA256.hexdigest([source, flags, V::Host::FLAGS, V::Host::FLOATS, V::Host::EXACT, V::Host::GATHERS, ENV["CC"], cpu].inspect))
      unless File.exist?(key)
        super(source, out, flags)
        FileUtils.cp(out, "#{key}.#{Process.pid}")
        File.rename("#{key}.#{Process.pid}", key)
      end
      FileUtils.cp(key, out)
    end
  end)
end

# `items.map(&block)` in JOBS processes, in the order of the items. What a block raises is [:raised, text].
def pool(items)
  return [] if items.empty?

  jobs = Integer(ENV.fetch("JOBS", Etc.nprocessors.to_s))
  got = Array.new(items.size)
  queue = (0...items.size).to_a
  $stdout.flush
  start = lambda do
    job_r, job_w = IO.pipe
    res_r, res_w = IO.pipe
    pid = fork do
      job_w.close
      res_r.close
      while (line = job_r.gets) && line != "end\n"
        i = line.to_i
        value = begin
          yield(items[i])
        rescue StandardError => e
          [:raised, "#{e.class}: #{e.message[0, 600]}"]
        end
        data = Marshal.dump([i, value])
        res_w.write([data.bytesize].pack("N"), data)
        res_w.flush
      end
      PEERS[Process.pid]&.close
      $stdout.flush
      exit!(0)
    end
    job_r.close
    res_w.close
    { pid:, to: job_w, from: res_r, job: nil }
  end
  workers = []
  give = lambda do |w|
    w[:job] = queue.shift
    w[:to].puts(w[:job] || "end")
    w[:to].flush
  end
  [jobs, items.size].min.times { workers << start.() }
  workers.each { |w| give.(w) }
  until workers.empty?
    IO.select(workers.map { |w| w[:from] })[0].each do |io|
      w = workers.find { |v| v[:from] == io }
      head = io.read(4)
      if head
        i, value = Marshal.load(io.read(head.unpack1("N")))
        got[i] = value
        give.(w)
        next
      end
      _, status = Process.wait2(w[:pid])
      workers.delete(w)
      [w[:to], w[:from]].each(&:close)
      next unless w[:job]

      got[w[:job]] = [:raised, "the process ended: #{status}"]
      workers << (fresh = start.())
      give.(fresh)
    end
  end
  got
end

# --- Models and arrays

# The names of a model's inputs, and the path of its bytes: model is a Onnx::Model or bytes.
def saved(model)
  bytes = model.is_a?(String) ? model : V::Onnx.serialize(model)
  graph = model.is_a?(String) ? UopGen::OnnxModel.parse(bytes).graph : model.graph
  names = graph.inputs.map(&:name).reject { |n| graph.initializers.key?(n) }
  Dir.mktmpdir("model") do |dir|
    path = File.join(dir, "model.onnx")
    File.binwrite(path, bytes)
    yield path, names
  end
end

def by_ort(model, images)
  got = saved(model) do |path, names|
    feeds = names.zip(images).reject { |_, x| x.nil? }.to_h { |n, x| [n, Arr.new(x.dtype, x.shape.size == 2 ? [1, 1, *x.shape] : [1, *x.shape], x.bytes)] }
    peer.run(path, feeds, threads: 1)
  end
  # [1, 1, W, 3 or 4] is one row of colours if the image was, not a plane of 3 or 4 columns
  row = images.any? { |x| x.shape.size == 3 && x.shape[0] == 1 }
  got.map do |v|
    plane = v.shape[1] == 1 && !(row && [3, 4].include?(v.shape[3]))
    Arr.new(v.dtype, v.shape.drop(plane ? 2 : 1), v.bytes)
  end
end

BASE = ["-fopenmp", "-fsanitize=undefined", "-fno-sanitize-recover=all"]
BUILDS = { "this machine" => nil, "AVX2" => ["-O2", "-mavx2", "-fopenmp"], "x86-64" => ["-O1", *BASE] }.freeze
X86 = Etc.uname[:machine] == "x86_64"

def kernel_run(f, images)
  got = f.run(*images.map(&:bytes))
  got.zip(f.outputs).map { |b, size| Arr.new(f.float ? "float32" : "uint8", size, b) }
end

# Compiled for one of BUILDS and run on 2 to 5 threads, which the size chooses.
def by_code(model, images, threads = nil)
  total = images.sum(&:size)
  threads ||= total / 7 % 4 + 2
  how = X86 ? BUILDS.keys[total % BUILDS.size] : "this machine"
  f = V::Host.load(model, threads, BUILDS[how] || V::Host::FLAGS)
  got = kernel_run(f, images)
  # the rows that are written another way for nfcc, and the resampling loops in asm (which need AVX2), by the same compiler
  if ["#ifdef __EDG__\n  for (", "\n  IMAGE_FIR(", "\n  IMAGE_PICK(", "\n  image_transpose(", "\n  image_table("].any? { |s| f.source.include?(s) }
    edg = kernel_run(V::Host.load(model, threads, [*(BUILDS[how] || V::Host::FLAGS), "-D__EDG__"]), images)
    edg.each_with_index { |e, i| got[i] = e unless same([e], [got[i]]) } # which then differs from what is wanted
  end
  got
end

def same(got, want) = got.size == want.size && got.zip(want).all? { |g, w| g.shape == w.shape && g.dtype == w.dtype && g.bytes == w.bytes }

# Only ai.onnx operators and no functions
def standard(model)
  if model.is_a?(String)
    return false if V::Wire.fields(model).any? { |f| f[0] == 25 }

    model = UopGen::OnnxModel.parse(model)
  end
  model.graph.nodes.all? { |n| ["", "ai.onnx"].include?(n.domain) }
end

def outer(v) = v.flat_map { |a| v.map { |b| a * b } }.join(" ")

# --- ffmpeg

CURVE, COLOURS = %w[curve.cube colours.cube].map { |n| File.join(HERE, n) }

# The filters of scripts/uopgen/vision/filters/float.rb, on float planar RGB
FLOAT = ["exposure=1.5:black=0.1", "exposure=-3:black=-1", "colorchannelmixer=.393:.769:.189:0:.349:.686:.168:0:.272:.534:.131", "colorchannelmixer=rr=-1.3:bg=2",
  "colorlevels=rimin=0.1:gimax=0.7:bomin=0.2:romax=0.5", "colorlevels=rimin=0.9:rimax=0.2:gomin=0.8:gomax=0.1", "tonemap", "tonemap=clip:param=0.7,tonemap=reinhard:param=0.3",
  "tonemap=hable:peak=100", "tonemap=mobius:param=0.8:peak=2", "tonemap=linear:param=2.5:peak=4,exposure", "split[a][b];[b]exposure=1[c];[a][c]multiply=scale=1.5:offset=-0.25:planes=5"]
G3 = "1 2 1 2 4 2 1 2 1"
G5 = outer([1, 2, 3, 2, 1])
COMMANDS = ["negate", "hflip,vflip", "lut=val*0.8+7", "lut=c0='if(gt(val,100),val-20,2^3^2+val)'", "lut=c0=clip(val*1.2\\,16\\,235)", "lut=c0=negval", "lut=c0=gammaval(0.7)", "lut=c0=gammaval709(1.5)",
    "lut=c0=-val^2/255+255", "lut=c0=mod(val\\,16)*16", "limiter=20:200", "limiter=max=99", "erosion,dilation=coordinates=255:threshold0=255", "dilation=threshold0=0", "convolution=0m='#{G3}'",
    "convolution='#{G5}':0bias=3", "convolution=0m=#{G3.tr(' ', '|')}:0rdiv=1/20", "convolution=0m='0 -1 0 -1 5 -1 0 -1 0'", "transpose", "transpose=1", "transpose=dir=cclock",
    "transpose=clock_flip", "crop=20:30", "crop=iw/2:ih/3:5:7", "crop=w=in_w-11:h=ow/2:x=iw-ow:y=(ih-oh)/4", "crop=out_w=oh:out_h=21", "crop=20:30:1000:-5", "null,copy,pixdesctest",
    "realtime=speed=50,cue", "hflip@first,transpose=clock,erosion,lut=val/2,negate", "hflip , vflip , negate"].map { |c| ["gray", c] }
COMMANDS.concat(["yuv420p", "yuv444p", "gbrp"].flat_map { |f| ["hflip,negate", "lut=val+9", "lut=c0=255-val:c2=maxval+minval-val", "crop=31:27:3:5", "crop=31:27:3:5:exact=1", "transpose=1,vflip", "convolution=0m='#{G3}':1m='#{G5}':2bias=4",
    "erosion=threshold1=0,dilation", "limiter=30:90:planes=5"].map { |c| [f, c] } })
COMMANDS.concat([["yuv420p", "negate=components=y"], ["yuv422p", "negate=components=u+v,vflip"], ["gbrp", "negate=components=r,lutrgb=g=val/3:b=17"], ["yuv444p", "lutyuv=u=128:v=128"],
  ["yuv422p", "crop=30:21:7:7,hflip"], ["yuv440p", "crop=33:20,negate"]])
GRAPHS = [["gray", "[0:v]negate,hflip[a];[a]vflip[out]"], ["gray", "[0]negate"], ["yuv420p", "[a]vflip;[0:v]hflip[a]"],
  ["gray", "[0:v]split[a][b];[b]hflip,nullsink;[a]negate[out]"], ["yuv420p", "split[a][b];[a]nullsink;[b]vflip"]]
# The operators of vision/filters/near.rb, places.rb and others: formats, filters. SIZE are frames whose planes have no odd size.
SIZE = [56, 68]
YUV = ["yuv420p", "yuv422p", "yuv444p", "yuv440p"]
GREY = ["gray", "gbrp", "yuv420p", "yuv422p"]
# Sources (vision/filters/sources.rb): graphs that draw their picture, of which one frame is taken, and graphs that put one and the
# video together. "gray" is the format of the input that they do not read
SOURCED = ["64x48", "63x47", "17x9"].flat_map { |s| [["color=c=0x3a9fd1@0.4", ["gray", "yuv420p", "yuv422p", "yuv440p", "yuv444p", "yuva420p", "rgb24", "bgra", "argb", "gbrap"]], ["smptebars", YUV], ["smptehdbars", YUV], ["pal75bars", YUV],
    ["pal100bars", YUV], ["rgbtestsrc", ["rgba", "bgr24", "gbrp"]], ["yuvtestsrc", ["yuv444p"]],
    ["zoneplate=kx=300:ky=17:kxy=5:kx2=9:ky2=-7:k0=13:ku=100:kv=-40:xo=3:yo=-5:precision=12", ["yuv444p"]]].flat_map { |n, fs| fs.map { |f| ["gray", "#{n}#{(n.include?("=") ? ":" : "=")}s=#{s},format=#{f}[out]"] } } } + [2, 3, 6].flat_map { |n| ["rgb24", "abgr", "gbrap"].map { |f| ["gray", "haldclutsrc=#{n},format=#{f}[out]"] } } + ["reference", "skintones"].flat_map { |p| ["64x64", "9x9"].map { |s| ["gray", "colorchart=preset=#{p}:patch_size=#{s}[out]"] } } + [["gray", "colorchart,format=rgb24[out]"], ["gray", "rgbtestsrc=s=30x20:complement=1,format=rgb24[out]"], ["gray", "smptebars,format=yuv420p,negate,hflip[out]"],
  ["gray", "color=red:s=20x20,format=gray[a];color=blue:s=20x20,format=gray[b];[a][b]hstack[out]"]] +
  ["colorspectrum=s=64x48", "colorspectrum=s=63x47:type=white", "colorspectrum=s=17x9:type=all", "colorspectrum=s=5x2:type=2"].map { |n| ["gray", "#{n}[out]"] } +
  [["gray", "nullsrc=s=40x30,format=gray,geq=lum=X*Y+3[out]"], ["gray", "nullsrc=s=40x30,format=yuv420p,geq=X+Y:128:Y[out]"],
   ["gray", "nullsrc=s=33x21,format=gbrp,geq=r=X*7:g=Y*11:b=X+Y,negate[out]"]]
MIXED = [["yuv420p", "color=red@0.5:s=20x20,format=yuva420p[c];[0:v][c]overlay=4:6:shortest=1[out]"], ["yuv420p", "color=navy:s=48x40,format=yuv420p[c];[c][0:v]overlay=W-w:2:shortest=1[out]"],
    ["yuv420p", "smptebars=s=48x40,format=yuv420p[c];[0:v]format=yuv420p[v];[c][v]overlay=10:10:shortest=1[out]"],
    ["yuv420p", "[0:v]format=yuv420p[v];rgbtestsrc=s=48x40,format=rgb24,format=yuv420p[c];[v][c]blend=all_mode=difference:shortest=1[out]"],
    ["yuv420p", "smptehdbars=s=48x40,format=yuv420p[c];[0:v][c]hstack=shortest=1[out]"],
    ["yuv444p",
      "color=0x123456:s=48x40,format=yuv444p[a];zoneplate=s=48x40:kx2=40:ky2=40,format=yuv444p[b];[0:v][a]blend=all_mode=screen:shortest=1[m];[m][b]blend=all_mode=average:shortest=1[out]"],
    ["gbrp", "haldclutsrc=4,format=gbrp[h];[0:v][h]haldclut=shortest=1[out]"], ["yuv420p", "testsrc2=s=64x64,format=yuva420p[c];[0:v]format=yuv420p[v];[v][c]overlay=4:2:shortest=1[out]"],
    ["yuv420p", "testsrc=s=48x40,format=yuv420p[c];[0:v][c]blend=all_mode=average:shortest=1[out]"],
    ["rgb24", "gradients=s=48x40:c0=red:c1=blue:seed=1,format=rgba,format=rgb24[c];[0:v][c]hstack=shortest=1[out]"]].map { |f, c| [f, c] }
# Sources whose picture changes with time (vision/filters/moving.rb), alone: graphs of which the first frames are taken. Their
# frames are drawn in Python and are inputs of the model; what follows them is the model's work
MOVING = [[12,
      ["testsrc=s=161x75:r=30000/1001:n=2", "testsrc=s=7x5", "testsrc,format=yuv420p,negate", "testsrc2=s=199x101:alpha=128,format=yuva420p", "testsrc2=s=130x72:r=3,format=yuv422p",
        "testsrc2=s=82x78,format=gbrp", "testsrc2=s=66x65,format=bgra", "testsrc2=s=9x9,format=rgb24", "testsrc2,format=gray,hflip", "cellauto=s=64x40:seed=5,format=gray",
        "cellauto=p='@ @@':s=33x20:full=0:rule=90,format=gray", "cellauto=p=@@.@:scroll=0:stitch=0:start_full=0,format=gray", "life=s=40x30:seed=7,format=gray",
        "life=s=40x30:seed=7:stitch=0:rule=B36/S23,format=gray", "life=s=40x30:seed=7:mold=10:death_color=red:mold_color=0x008000,format=rgb24", "sierpinski=s=81x60:seed=3,format=rgb24",
        "sierpinski=s=81x60:seed=3:type=triangle:jump=7,format=rgb24", "gradients=s=64x48:c0=red:c1=blue:seed=1:speed=0.3",
        "gradients=s=64x48:c0=red:c1=0x00ff0080:c2=blue:n=3:x0=0:y0=0:x1=60:y1=40:type=radial:speed=1", "gradients=s=64x48:c0=red:c1=blue:seed=4:t=circular:speed=0.2",
        "gradients=s=64x48:c0=white:c1=blue:c2=black:n=3:seed=9:t=spiral,format=rgb24", "mptestsrc=m=1",
        *"dc_luma dc_chroma freq_luma freq_chroma amp_luma amp_chroma cbp mv ring1 ring2".split.map { |t| "mptestsrc=t=#{t}" }]],
    [1, ["allrgb", "allyuv,format=yuv444p", "allyuv,format=gbrp"]],
    [3, ["mandelbrot=s=64x48,format=rgb24", "mandelbrot=s=47x33:maxiter=100:inner=black,format=rgb24",
         "mandelbrot=s=40x30:maxiter=500:inner=period:outer=iteration_count,format=rgb24",
         "mandelbrot=s=40x30:maxiter=60:inner=convergence:outer=outz,format=rgb24",
         "mandelbrot=s=32x24:outer=white:start_x=-0.5:start_y=0:end_pts=2:end_scale=1,format=rgb24",
         "mandelbrot=s=40x30:maxiter=200:morphamp=0.1,format=rgb24"]]].flat_map { |frames, names| names.map { |n| [n, frames] } }
WRITTEN = [[["gray", "yuv420p", "yuv422p", "yuv444p"],
      ["eq", "eq=contrast=1.5:brightness=-0.1", "eq=contrast=-3:saturation=2.5", "eq=gamma=1.7:gamma_r=0.6:gamma_b=1.3", "eq=contrast=9:gamma=0.4:gamma_weight=0.3"]],
    [["gbrp", "rgb24", "bgr24"],
      ["colorlevels=rimin=0.1:gimax=0.7:bomin=0.2:romax=0.5", "colorlevels=rimin=0.9:rimax=0.2", "curves=vintage", "curves=all='0/0 0.3/0.7 1/1':interp=pchip",
        "curves=r='0.2/0.9 0.5/0.1 0.8/0.7':g='0.4/0.3':master='0/0.1 1/0.8'", "curves=preset=strong_contrast:blue='0/1 1/0':interp=1", "curves=cross_process,curves=negative",
        "colorchannelmixer=.393:.769:.189:0:.349:.686:.168:0:.272:.534:.131", "colorchannelmixer=rr=-1.3:bg=2", "colorbalance=rs=.3:gm=-.4:bh=.6:rm=1", "colorbalance=bs=-1:gh=-0.77", "vibrance=0.7",
        "vibrance=-1.3:rbal=2:gbal=-3:bbal=0.4:alternate=1", "colorcontrast=rc=.5:gm=-.3:by=1:rcw=.7:gmw=.2:byw=1", "colorcontrast=rc=-.8:rcw=1:pl=.6"]],
    [GREY,
      ["boxblur", "boxblur=3:1", "boxblur=lr=min(cw\\,ch)/5:lp=3:cr=1:cp=1", "avgblur", "avgblur=5:sizeY=2", "avgblur=40:planes=5", "median", "median=planes=1", "erosion=coordinates=7",
        "erosion=coordinates=90:threshold0=30:threshold1=9", "dilation=threshold0=9", "dilation=coordinates=129:threshold2=0", "inflate", "inflate=threshold0=20", "deflate,inflate=threshold1=0",
        "deflate=threshold0=3", "prewitt", "prewitt=scale=0.3:delta=17.5", "sobel", "sobel=scale=1.7", "sobel=planes=1:delta=20", "roberts=scale=2:delta=0.1", "scharr", "scharr=0xF:3:9", "kirsch",
        "kirsch=scale=0.2:delta=9", "pixelize", "pixelize=5:7:min", "pixelize=w=9:h=30:mode=max:planes=3", "pixelize=200:200", "pad=iw+20:ih+10:4:6",
        "pad=w=100:h=ow*3/4:x=(ow-iw)/2:y=(oh-ih)/2:color=0x336699", "pad=90:0:-1:0:Orange", "fillborders=4:6:2:8", "fillborders=5:3:7:1:mirror", "fillborders=5:3:7:2:reflect",
        "fillborders=8:6:4:2:mode=wrap", "fillborders=8:6:4:2:mode=fixed:color=red", "fillborders=8:6:4:9:mode=fade:color=0x80c0e0", "field", "field=bottom", "il=d:d", "il=l=i:c=i:ls=1:cs=1",
        "il=d:d:ls=1", "il=ls=1", "lut=val/2,boxblur=1,hflip,avgblur=2,erosion", "setsar=1,setdar=16/9,setfield=tff,median"]],
    [YUV,
      ["unsharp", "unsharp=3:7:-1.3:5:5:0.8", "unsharp=13:9:1.5", "hue=s=0", "hue=h=40:s=1.7:b=-2", "hue=H=PI/3", "chromashift=3:-2:-4:1", "chromashift=cbh=-7:crv=6:edge=wrap",
        "swapuv,shuffleplanes=0:2:1:0", "colorcorrect=.1:-.2:.3:.05:1.4", "colorcorrect=saturation=-2", "drawbox=10:12:30:20:red@0.4", "drawbox=x=5:y=3:w=21:h=13:color=yellow:t=fill",
        "drawbox=7:9:11:13:invert:2,drawgrid=w=11:h=9:c=blue@.3", "drawbox=x=-5:y=ih-h-t:w=iw/2:h=0x15:t=5", "drawgrid=x=3:y=1:w=iw/3:h=ih/4:t=2:c=invert", "setrange=full,format=gbrp",
        "setparams=range=tv:colorspace=bt709,format=rgb24"]],
    [["rgb24", "bgr24"], ["drawbox=10:12:30:20:red@0.4", "drawgrid=w=11:h=9:c=blue@.3,drawbox=c=invert:t=4", "field,il=d", "pad=80:70:5:3:teal", "extractplanes=g,avgblur"]],
    [["yuv420p", "yuv422p", "yuv444p"], ["colormatrix=bt709:bt601", "colormatrix=smpte240m:bt2020", "colormatrix=bt470:fcc,format=gbrp", "colormatrix=bt601:bt709,scale=40:40,format=rgb24"]],
    [["yuv444p", "gbrp"], (1...25).map { |m| "removegrain=#{m}:#{m}:0:#{m}" } + ["removegrain=13:15:4", "removegrain=5:14", "removegrain=13:14", "dilation,removegrain=19:4:18"]],
    [GREY, ["cas", "cas=1", "cas=0.4:planes=1", "scroll=hpos=0.3", "scroll=vpos=.77:hpos=0.5", "scroll=hpos=1:vpos=.01", "swaprect", "swaprect=20:10:3:5:30:40"]],
    [["rgb24", "bgr24"],
      ["swaprect=w=20:h=h:x1=0:y1=0:x2=w-20:y2=0", "huesaturation=40", "huesaturation=-100:.3:-.2:lightness=1", "huesaturation=50:lightness=1:rw=.7:gw=.2:bw=.1",
        "huesaturation=saturation=-1:strength=100", "huesaturation=90:.5:.1:r+c+b:20", "huesaturation=33:colors=y+g:strength=3.7:rw=.2:gw=.7:bw=.1", "selectivecolor=greens=.5 0 -.33 0:blues=0 .27",
        "selectivecolor=relative:whites=.1 -.9 .4 .3:neutrals=.2 .2 -.7 -.4:blacks=-1 1 0 1", "selectivecolor=reds=1 -1 .3 .2:yellows=.4 .5 .6 .7:cyans=-.1 -.2 -.3 -.4:magentas=0 0 0 1",
        "selectivecolor"]],
    [["gbrp", "rgb24", "bgr24"], ["colortemperature", "colortemperature=1500", "colortemperature=12000:.7:1", "colortemperature=3300:pl=.4"]],
    [YUV, ["colorize", "colorize=200:.8:.3:.6", "colorize=310:0:.7:0"]],
    [["yuv420p", "yuv422p", "yuv444p"], ["chromahold=red:.3", "chromahold=0x80a0c0:.1:.3", "chromahold=0x80a0c0:.2:.1:yuv=1"]],
    [["gbrp"], ["rgbashift=rh=3:gv=-4:bh=-2", "rgbashift=5:1:-9:0:0:7:edge=wrap", "shuffleplanes=2:0:1:0"]],
    [["rgb24", "bgr24", "gbrp"], ["lut1d", "lut1d=interp=nearest", "lut1d=interp=cubic"] + ["linear", "cosine", "cubic", "spline", "nearest"].map { |i| "lut1d=#{CURVE}:#{i}" }],
    [["rgb24", "bgr24"], ["super2xsai", "hflip,super2xsai,crop=60:60"]],
    [["gray", "gbrp", "yuv444p"], ["shufflepixels=seed=3", "shufflepixels=inverse:w=7:s=0", "shufflepixels=m=vertical:h=4:s=4294967295", "shufflepixels=1:1:h=17:s=12"]],
    [["rgb24", "gbrp", "yuv422p", "yuv444p"], ["setfield=tff,fieldorder=bff", "setparams=bff,fieldorder", "fieldorder=bff", "setfield=tff,setfield=prog,fieldorder=bff"]],
    [["gbrp", "yuv420p", "yuv422p", "yuv444p"],
      ["pseudocolor=c0=val/2+30:c1=255-val:c2=val", "pseudocolor='if(between(val,50,200),255-val,-1):val:val*1.5:i=1:opacity=.4'", "pseudocolor=ymax-val:umin+val/2:val*2:i=2"]],
    [["gray"], ["pseudocolor='val*val/99'", "pseudocolor=opacity=.3:c0=255-val"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } }
# With alpha; stereoscopic; and other operators of vision/filters/keyed_ops.rb
RGBA = ["rgba", "bgra", "argb", "abgr"]
YUVA = ["yuva420p", "yuva422p", "yuva444p"]
WRITTEN.concat([[RGBA,
      ["null", "negate", "negate=negate_alpha=1", "negate=components=r+a", "lutrgb=r=negval:a=val/3", "hflip,crop=31:27:5:3,transpose", "alphaextract",
        "extractplanes=r+a[a][b];[a][b]blend=all_mode=average", "split[a][b];[b]alphaextract,negate[c];[a][c]alphamerge", "format=gbrp", "format=rgb24,format=bgra", "format=yuv420p", "format=gray",
        "split[a][b];[b]vflip[c];[a][c]hstack", "colorkey", "colorkey=white:.3:.2", "colorkey=0x4080c0:.2,colorhold=red:.4:.1", "colorhold=blue:.5", "despill", "despill=blue:.3:.2:.4:-.6:.1:.5:1",
        "stereo3d=irl:sbsr", "stereo3d=abl:icr", "lut3d", "lut3d=#{COLOURS}:interp=trilinear"]],
    [["bgr0"], ["null", "hflip", "format=gbrp", "format=yuv444p"]],
    [["gbrap"], ["negate", "negate=negate_alpha=1,vflip", "format=rgba", "alphaextract", "lut=c3=negval", "format=gbrp,format=argb", "lut3d=#{COLOURS}"]],
    [YUVA,
      ["negate=components=y+a", "negate,hflip", "lutyuv=a=val/2:y=negval", "alphaextract", "vflip,crop=30:20", "lumakey", "lumakey=.5:.2:.1", "lumakey=.9:.3:1", "hsvkey", "hsvkey=30:.5:.5:.3:.2",
        "hsvkey=-30:-.5:.5:.3", "hsvkey=hue=200:sat=-.4:val=-.3:similarity=.1:blend=1", "hsvhold=100:.3:.2:.4:.1", "monochrome", "yaepblur=2:15", "split[a][b];[b]vflip[c];[a][c]vstack",
        "chromanr=40"]],
    [["yuva420p"], ["format=yuv420p", "delogo=10:12:20:15", "chromanr=thres=70:distance=euclidean"]], [["yuv444p"], ["format=yuva444p,negate=components=a"]],
    [["yuv420p", "yuv422p", "yuv444p"],
      ["format=rgba", "format=bgra", "hsvhold", "hsvhold=200:.4:-.3:.3:.3", "hsvhold=30:.4:.6:.5", "edgedetect=mode=canny", "edgedetect=mode=canny:low=.1:high=.4:planes=y+v"]],
    [YUV,
      ["monochrome", "monochrome=.3:-.2:2:.4", "monochrome=cb=-1:cr=1:size=.1:high=1", "chromanr", "chromanr=20:3:2:2:1", "chromanr=100:1:4:1:3:distance=euclidean", "yaepblur", "yaepblur=9:7:1000",
        "yaepblur=1:1:1", "yaepblur=r=20:s=100000", "crop=30:20,yaepblur=14:3:300", "delogo=1:1:20:9", "delogo=11:13:21:17:show=1", "delogo=x=30:y=40:w=25:h=27", "stereo3d=sbsl:abr",
        "stereo3d=icr:ml", "stereo3d=abr:chl", "stereo3d=icl:chr", "stereo3d=sbs2r:irl"]],
    [[*YUV, "gbrp", "yuva420p"],
      ["maskfun", "maskfun=sum=65535", "maskfun=low=100:high=200:sum=255", "maskfun=50:180:5:77:130", "maskfun=planes=1:sum=200:low=0:high=254:fill=999", "maskfun=planes=0:sum=0",
        "crop=31:17,maskfun=sum=128"]],
    [["rgb24", "bgr24", "gbrp", "rgba", "gbrap"],
      ["normalize", "normalize=independence=0", "normalize=strength=.3:independence=.6", "normalize=blackpt=red:whitept=blue", "normalize=white:black", "crop=31:17,normalize=strength=0",
        "lutrgb=r=77,normalize", "lutrgb=r=77,normalize=blackpt=white:independence=1", "lutrgb=r=val/4+100:g=val/2,normalize=strength=.9"]],
    [["gray"], ["edgedetect", "edgedetect=mode=colormix:high=0:low=0", "edgedetect=low=.05:high=.1", "delogo=3:4:40:50"]],
    [["gbrp"], ["edgedetect=mode=colormix", "edgedetect=mode=canny:planes=r+b", "edgedetect=mode=2"]],
    [["rgb24", "bgr24", "gbrp"], ["", "#{COLOURS}:"].flat_map { |f| ["nearest", "trilinear", "tetrahedral", "pyramid", "prism"].map { |i| "lut3d=#{f}interp=#{i}" } }],
    [["rgb24", "bgr24"],
      ["stereo3d", "hflip,stereo3d=sbsl:arcc"] + ["sbsr", "abl", "irr", "icl", "icr"].flat_map { |i| ["arbg", "argg", "arcg", "arch", "arcd", "agmg", "agmh", "agmc", "agmd", "aybg", "aybh", "aybc", "aybd"].map { |o| "stereo3d=#{i}:#{o}" } }]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } })
WRITTEN.concat(["sbsl", "sbsr", "abl", "ab2r", "irl", "irr", "icl", "icr"].flat_map { |i| ["sbsr", "abl", "irl", "irr", "icl", "icr", "ml", "mr", "chl", "chr"].select { |o| [i[0...2], o[0...2]] != ["ir", "ch"] }.map { |o| ["gbrp", "stereo3d=#{i}:#{o}"] } })
# Pixels from anywhere (vision/filters/warp_ops.rb), expressions of them (vision/filters/geq.rb), and what 32 bits are too few for
SHIFTED = ["gray", "yuv420p", "gbrp", "yuva420p"]
ANY = ["gray", "yuv420p", "yuv422p", "yuv440p", "yuva444p", "gbrap"]
WARPED = [[SHIFTED + ["rgb24", "bgra", "argb"],
      ["rotate=.3", "rotate=-2:bilinear=0:c=0x80c040@.5", "rotate=PI/6:ow=rotw(PI/6):oh=roth(PI/6)", "rotate=PI/2:oh=iw:ow=ih", "rotate=PI", "rotate=3*PI/2:oh=iw:ow=ih",
        "rotate=9:out_w=30:out_h=ow*2:c=red"]],
    [ANY,
      ["shear=.3:.2", "shear=-1.2:.7:interp=nearest:c=blue@.3", "lenscorrection=k1=-.2:k2=.1", "lenscorrection=.3:.6:.5:-.4:i=bilinear:fc=red@.5", "perspective=5:3:W-7:4:2:H-3:W-4:H",
        "perspective=5:3:W-7:4:2:H-3:W-4:H:cubic:destination", "perspective=-9:3:W+7:4:2:H-3:W-4:H:interpolation=cubic", "perspective=x0=9:y3=H*.8:sense=destination"]],
    [["gray", "yuv420p", "yuv422p", "rgb24", "bgr24"], ["vignette=dither=0", "vignette=PI/3:w/3:h*.6:dither=0", "vignette=dither=0:mode=backward"]],
    [ANY, ["deband", "deband=.3:.2:.1:.3:9", "deband=.3:.2:.1:.3:-7:-1:0", "deband=range=0", "guided", "guided=5:.03:fast:2:planes=7", "guided=radius=1:eps=.5:planes=2"]],
    [["yuv444p", "yuva444p", "gbrp", "gbrap"], ["deband=.3:.2:.1:.3:c=1", "deband=.3:.2:.1:.3:9:-2:0:1"]],
    [["gray", "yuv420p", "yuv422p", "yuv440p", "yuv444p", "gbrp"], ["gradfun", "gradfun=5:7", "gradfun=.51:32", "gradfun=strength=25:radius=4"]],
    [ANY[1..], ["noise=alls=20", "noise=c0s=30:c0f=p:c1s=9", "noise=alls=40:allf=u+p:all_seed=9", "noise=c1s=7:c1f=u"]],
    [["yuva420p", "yuva422p", "yuva444p"], ["chromakey=green:.3", "chromakey=red:.3:.2", "chromakey=0x804020:.2:.1:yuv=1"]],
    [["yuv420p", "yuv422p", "yuv444p"],
      ["colorspace=iall=bt709:all=bt2020", "colorspace=iall=bt601-6-525:all=bt709:format=yuv420p", "colorspace=bt709:iall=bt709:irange=tv:range=pc",
        "colorspace=smpte240m:iall=bt470m:wpadapt=vonkries", "colorspace=bt470bg:iall=bt470m:wpadapt=identity:format=yuv444p", "colorspace=bt709:iall=bt601-6-625:fast=1",
        "colorspace=ispace=bt709:iprimaries=smpte431:itrc=srgb:space=bt2020nc:primaries=film:trc=linear", "colorspace=bt709:iall=bt709:format=yuv422p", "colorspace=bt2020:iall=bt709,format=gbrp"]],
    [["gray", "yuv420p", "yuv422p", "yuva420p"],
      ["geq='p(X,Y)*0.7+20'", "geq='lum(X+5*sin(Y/7),Y)':cb=128:cr='cr(X,Y)'", "geq=lum='p(W-X,H-Y)':interpolation=nearest", "geq='X*Y/7':cr=lum(X*W/SW\\,Y)", "geq='255*sin(hypot(X-W/2,Y-H/2)/9)'",
        "geq='p(p(X,Y)/8,Y)'", "geq='abs(p(X,Y)-p(X+1.5,Y+.25))'", "geq='mod(p(X,Y)+X,17)*3'", "geq='round(p(X+.5,Y)/3)*3+trunc(p(X,Y+.5)-90)+ceil(p(X+.3,Y))'", "geq='sqrt(p(X,Y)^2+p(X+1,Y)^2)'",
        "geq='clip(p(X+.5,Y)*2,16,235)-lerp(p(X,Y),p(Y,X),.3)'", "geq='between(p(X+.5,Y),50,100)*p(X,Y)+ifnot(lt(p(X,Y),p(X+1,Y)),9)'", "geq='p(X*1.3-3,Y*.7)'",
        "geq='p(X+Y/3,Y-X/3)':a=alpha(X\\,Y)*X/W", "geq='lum(X,Y)*(1-X/W*SW)'", "geq='p(X,Y)*hypot(X,Y)/50'", "geq='p(X,Y)*3-900-gauss(X/9)*50'",
        "geq='sgn(p(X,Y)-p(X+1,Y))*40+max(p(X,Y),p(X,Y+1))-min(p(X,Y),p(X+1,Y))'", "geq='if(gte(p(X,Y),p(X+1,Y)),eq(p(X,Y),p(X,Y+1))*99,lte(p(X,Y),p(X,Y+1))*7+not(p(X+1,Y))*3)'",
        "geq='pow(p(X,Y),1.1)'"]],
    [["gbrp", "gbrap"], ["geq=r='b(X,Y)':g='(r(X,Y)+b(X,Y))/2':b='hypot(X-W/2,Y-H/2)'", "geq=g='255-g(X,Y)'", "geq=b='g(X/2,Y/2)':i=n"]],
    [["gray", "yuv420p", "rgb24", "bgra"], ["perms=random,hflip", "fifo,perms=ro:3,fifo"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } }
# Blocks' edges smoothed (vision/filters/spatial.rb): widths that leave the last edge all of its pixels
WARPED.concat([[["gray", "yuv444p", "gbrp", "gbrap"],
      ["deblock", "deblock=weak:block=4:alpha=.6:beta=.4:gamma=.4", "deblock=block=7:alpha=1:beta=.2:gamma=.2:delta=.2", "deblock=block=16:alpha=.5:beta=.3:gamma=.3:delta=.3:planes=5",
        "crop=48:12,deblock=alpha=.5", "crop=8:40,deblock=alpha=.5:beta=.5:gamma=.5:delta=.5"]],
    [["yuv420p", "yuva422p"], ["deblock=weak:alpha=.3:beta=.2:gamma=.2", "crop=48:40,deblock=block=12:alpha=.5:beta=.3:gamma=.3:delta=.3"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } })
# Recursive filters (the Scans of vision/ints.rb, lrec and dblur_rows)
WARPED.concat([[["gray", "gbrp"],
      ["bilateral", "bilateral=sigmaS=20:sigmaR=.3:planes=7", "bilateral=sigmaS=512:sigmaR=1", "bilateral=sigmaS=0", "crop=1:9,bilateral=sigmaS=3", "crop=9:1,bilateral=sigmaS=3", "dblur",
        "dblur=angle=135:radius=12", "dblur=angle=0:radius=3", "dblur=angle=270:radius=300", "crop=1:9,dblur", "crop=9:1,dblur=angle=100", "crop=9:2,dblur=radius=8"]],
    [["yuv420p", "yuva422p", "gbrap"], ["bilateral=sigmaS=4:sigmaR=.2:planes=15", "bilateral=sigmaS=9:planes=2", "dblur=angle=200:radius=7:planes=5"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } })
# Noise taken away (vision/filters/denoise.rb), and pictures of a sphere (vision/filters/v360.rb)
KINDS = "e he c3x2 c6x1 c1x6 flat sg fisheye dfisheye cylindrical mercator ball".split
WARPED.concat([[["gray", "yuv420p", "yuv440p", "gbrp"],
      ["bitplanenoise=1:1", "bitplanenoise=bitplane=6:filter=1", "pp7=5", "pp7=40:hard", "pp7=qp=9:mode=soft", "nlmeans=3:3:0:5", "nlmeans=s=9:p=5:pc=3:r=3:rc=6"]],
    [["gray", "yuv422p", "yuva420p", "gbrap"], ["vaguedenoiser", "vaguedenoiser=9:hard:3:60", "vaguedenoiser=threshold=30:method=soft:percent=100:planes=5", "vaguedenoiser=4:nsteps=1:planes=1"]],
    [["yuv420p", "yuv422p", "yuva444p"], ["owdenoise", "owdenoise=ls=20:cs=3", "owdenoise=ls=0", "owdenoise=16:.5:300"]], [["yuv444p"], ["owdenoise=ls=20:cs=0"]], [["gbrp"], ["dctdnoiz=s=4.5"]],
    [["gray"],
      KINDS.each_with_index.map { |k, i| "v360=#{k}:e:w=60:h=40:yaw=#{i * 31 - 170}:pitch=#{i * 9 - 40}" } + KINDS.flat_map { |k| ["near", "cubic"].map { |i| "v360=e:#{k}:interp=#{i}:w=60:h=44:roll=40" } }],
    [["yuv420p", "yuv422p", "yuva444p", "gbrp"],
      ["v360", "v360=e:flat:lagrange9", "v360=c3x2:c6x1:sp16:in_forder=dlrbfu:in_frot=012301:out_forder=bfdulr:out_frot=321000:in_pad=.05:fout_pad=2",
        "v360=e:flat:in_stereo=sbs:h_fov=100:v_fov=70:ih_flip=1", "v360=dfisheye:e:in_stereo=tb:d_flip=1:h_offset=.2:id_fov=200", "v360=e:sg:in_trans=1:out_trans=1:h_flip=1:v_flip=1:d_fov=230",
        "v360=flat:fisheye:iv_flip=1:v_offset=-.3:rorder=ryp:yaw=20:roll=9"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } })
FEW = [[RGBA, ["epx=2", "epx"]], [["bgra"], ["hqx=2", "hqx", "hqx=4"]], [["bgr0"], ["xbr=2", "xbr", "xbr=4"]]].flat_map { |fs, cs| fs.flat_map { |f| cs.map { |c| [f, c] } } }
# Several branches. In a graph %s is the mode, or what is under test.
MODES = "addition grainmerge and average burn darken difference grainextract divide dodge exclusion extremity freeze glow hardlight hardmix heat lighten linearlight multiply
multiply128 negation normal or overlay phoenix pinlight reflect screen softlight subtract vividlight xor softdifference geometric harmonic hardoverlay".split
TWO = "split[a][b];[b]vflip,lut=255-val[c];[a][c]"
BRANCHES = ["gray", "gbrp", "yuv420p"].flat_map { |f| ["blend=all_mode=normal:all_opacity=0.3", "blend=c0_mode=screen:c0_opacity=.7:c1_mode=lighten", "blend=all_expr='A*0.7+B*.3'", "blend=c0_expr=if(gt(A\\,B)\\,A\\,B):c1_expr=(TOP+BOTTOM)/2",
    "lut2='(x+y)/2':c1=max(x\\,y)", "lut2=c0=abs(x-y)+w/10", "hstack", "vstack,hflip", "maskedthreshold=40", "maskedthreshold=mode=diff:threshold=20:planes=1"].map { |c| [f, TWO + c] } }
PAIRS = MODES.flat_map { |m| ["", ":all_opacity=0.6"].map { |o| ["gray", "split[a][b];[b]transpose[c];[a][c]blend=all_mode=#{m}#{o}"] } }
PAIRS.concat(["blend=all_mode=glow:all_opacity=0", "maskedthreshold=9", "maskedthreshold=9:1:diff", "blend=all_opacity=.77"].map { |c| ["gray", "split[a][b];[b]transpose[c];[a][c]" + c] })
BRANCHES.concat(["gray", "yuv422p", "gbrp"].flat_map { |f| ["maskedmin", "maskedmax=planes=1", "maskedmerge", "hstack=3", "vstack=inputs=3", "xstack=inputs=3:layout=0_0|w0_0|0_h0:fill=blue", "xstack=inputs=3:layout=0_0|0_h0|0_h0+h1"].map { |c| [f, "split=3[a][b][c];[b]vflip[d];[c]hflip,avgblur[e];[a][d][e]" + c] } })
THREE = "split=3[a][b][c];[b]vflip[d];[c]hflip,avgblur[e];[a][d][e]"
BRANCHES.concat(["gray", "yuv420p", "gbrp"].flat_map { |f| ["xmedian", "xmedian=percentile=.9:planes=5", "mix=3", "mix=inputs=3:weights=1 -.4 2:scale=.3", "mix=3:3 1:planes=2", "maskedclamp=3:9", "maskedclamp=planes=1", "limitdiff=.1:3:1",
    "limitdiff=reference=1:elasticity=0.5:threshold=.3"].map { |c| [f, THREE + c] } })
BRANCHES.concat(["gray", "yuv420p", "yuv440p", "yuv422p", "gbrp"].flat_map { |f| ["framepack=sbs", "framepack=tab", "framepack=lines", "framepack=columns", "mix", "limitdiff=.2:4", "limitdiff=.4:1.7:planes=1"].map { |c| [f, TWO + c] } })
BRANCHES.concat(["mix", "mix=weights=3 1:planes=1", "mix=planes=2"].map { |c| ["rgb24", TWO + c] })
BRANCHES.concat(["yuv444p", "gbrp"].flat_map { |f| ["premultiply", "unpremultiply", "premultiply=planes=2"].map { |c| [f, TWO + c] } })
BRANCHES.concat([["yuv444p", "setrange=pc," + TWO + "premultiply"], ["yuv420p", "scale=out_range=full,format=yuv444p," + TWO + "unpremultiply"]])
BRANCHES.concat(["[i]xmedian=5", "[i]mix=5:weights=1 2 3", "[i]xmedian=5:percentile=0"].map { |c| ["gray", "split=5[a][b][c][d][e];[b]vflip[f];[c]lut=val/2[g];[d]negate[h];[e]hflip[i];[a][f][g][h]" + c] })
BRANCHES.concat(["", ":percentile=1", ":percentile=.2"].map { |c| ["gray", "split=4[a][b][c][d];[b]vflip[f];[c]lut=val/2[g];[d]negate[h];[a][f][g][h]xmedian=4" + c] })
PAIRS.concat(["premultiply", "unpremultiply", "limitdiff=.3:2.2", "mix=weights=1 .37", "maskedthreshold=40"].map { |c| ["gray", "split[a][b];[b]transpose[c];[a][c]" + c] })
PAIRS.concat(["premultiply", "unpremultiply"].map { |c| ["yuv444p", "split[a][b];[b]transpose[c];[a][c]" + c] })
BRANCHES.concat(["threshold", "xstack=inputs=4:grid=2x2"].map { |c| ["yuv420p", "split=4[a][b][c][d];[b]vflip[e];[c]lut=val/2[f];[d]negate[g];[a][e][f][g]" + c] })
BRANCHES.concat([420, 422, 444].flat_map { |n| ["5:7", "x=W-w-3:y=(H-h)/2", "-10:-3", "W-9:H-7", "500:0"].map { |c| ["yuv#{n}p", "split[a][b];[b]crop=24:20,negate[c];[a][c]overlay=#{c}:format=yuv#{n}"] } })
# overlay with alpha: the alpha is the luma, turned over, and the main image a corner of the frame
BRANCHES.concat(["yuv420p", "yuv422p", "yuv444p", "gbrp"].flat_map { |f| ["iw:ih", "27:21"].flat_map { |size| ["5:7", "-11:-6", "500:0"].flat_map { |at| ["", ":alpha=premultiplied"].map { |pm| [f,
    "split=3[a][b][c];[a]crop=#{size}:exact=1[u];[b]format=#{(f == "gbrp" ? "gbrap" : "yuva" + f[3..])}[v];[c]vflip,extractplanes=#{(f == "gbrp" ? "g" : "y")}[m];[v][m]alphamerge[o];[u][o]overlay=#{at}:format=#{(f == "gbrp" ? "gbrp" : f[0...6])}#{pm}"] } } } })
BRANCHES.concat([["rgb24", "rgba"], ["rgb24", "abgr"], ["bgr24", "bgra"], ["bgr24", "argb"]].flat_map { |f, over| [["iw:ih", "3:5"], ["27:21", "-11:-6"]].flat_map { |size, at| ["", ":alpha=premultiplied"].map { |pm| [f, "split=3[a][b][c];[a]crop=#{size}:exact=1[u];[b]format=#{over}[v];[c]vflip,extractplanes=g,format=gray[m];[v][m]alphamerge[o];[u][o]overlay=#{at}:format=rgb#{pm}"] } } })
BRANCHES.concat(["extractplanes=y", "extractplanes=u+v[a][b];[a][b]hstack", "extractplanes=y+u+v[y][u][v];[v]negate[w];[y][u][w]mergeplanes=0x001020:yuv420p",
    "split[a][b];[b]swapuv[c];[a][c]mergeplanes=0x000112:yuv420p", "split[a][b];[b]scale=iw/2:ih/2,hflip[c];[a][c]overlay=W-w:H-h", "split[a],hflip[b];[b][a]vstack",
    "format=gbrp,extractplanes=r+g+b[r][g][b];[r][g][b]mergeplanes=0x102000:format=gbrp,format=yuv444p", "split[a][b];[a]format=gray[c];[b]format=gray,sobel[d];[c][d]blend=all_mode=lighten",
    "split[a][b];[a]boxblur=2[c];[b][c]blend=all_mode=grainextract,format=yuv444p"].map { |c| ["yuv420p", c] })
SMOOTH = "split=3[a][b][c];[b]lut=val/4+90[d];[c]hflip,lut=val/8+110[e];[a][d][e]"
BRANCHES.concat(["gray", "yuv420p", "yuv422p", "gbrp", "yuva444p", "rgb24", "bgra"].flat_map { |f| ["", "=blank", "=wrap", "=mirror"].map { |c| [f, SMOOTH + "displace" + c] } })
BRANCHES.concat(["gray", "argb"].map { |f| [f, "split=3[a][b][c];[a][b][c]displace=edge=mirror"] })
BRANCHES.concat(["gbrp", "rgb24", "bgra", "gbrap"].flat_map { |f| ["", "=interp=nearest", "=interp=trilinear", "=interp=prism", "=interp=pyramid"].map { |c| [f, "split[a][b];[b]crop=27:27:3:3[c];[a][c]haldclut" + c] } })
BRANCHES.concat([["yuv444p", "format=gbrp,split[a][b];[b]format=gbrp,crop=30:27[c];[a][c]haldclut"]])
BRANCHES.concat(["gray", "yuv420p", "gbrp"].flat_map { |f| ["", ":planes=3:eps=.002", ":mode=fast:radius=9:sub=3"].map { |c| [f, "split[a][b];[b]hflip[c];[a][c]guided=guidance=on" + c] } })
BRANCHES.concat(["gray", "yuv420p", "rgb24"].flat_map { |f| ["iw:-2", "main_w:main_h/2", "w=oh*main_a:h=ih", "20:30:flags=area"].map { |c| [f, "split[a][b];[b]crop=20:30[c];[a][c]scale2ref=" + c + "[d][e];[d]pad=60:70[f];[e]pad=60:70[g];[f][g]hstack"] } })
# The element of morpho is the second input: its pixels of 128 and more. All the sizes and modes, and an element with nothing in it
BRANCHES.concat(["gray", "gbrp", "yuv444p"].flat_map { |f| ["3:3", "5:4", "1:1", "7:2"].flat_map { |size| ["erode", "dilate", "open", "close", "gradient", "tophat", "blackhat"].map { |mode| [f, "split[a][b];[b]crop=#{size}:7:9[c];[a][c]morpho=#{mode}"] } } })
BRANCHES.concat(["open", "gradient:planes=2", "dilate:planes=1"].map { |c| ["yuv420p", "split[a][b];[b]crop=10:6:4:8[c];[a][c]morpho=" + c] })
BRANCHES.concat([["gray", "split[a][b];[b]crop=11:11:5:6[c];[a][c]morpho=open"]])
BRANCHES.concat(["0", "127", "128"].map { |c| ["gray", "split[a][b];[b]crop=3:3,lut=" + c + "[d];[a][d]morpho=blackhat"] })
# varblur: the radius of every pixel from the second input, noise or a picture, with the radii between whole ones
BRANCHES.concat(["gray", "yuv420p", "gbrp"].flat_map { |f| ["negate", "hflip", "lut=val/16"].flat_map { |second| ["", "=max_r=3", "=min_r=2:max_r=20", "=min_r=7:max_r=2:planes=1", "=max_r=255"].map { |c| [f, "split[a][b];[b]" + second + "[c];[a][c]varblur" + c] } } })
# hysteresis, floodfill and estdif: a flood fill and a slope that each pixel gets from the one before it (loop_kernels.rb)
BRANCHES.concat(["gray", "yuv420p", "yuv444p", "gbrp"].flat_map { |f| ["", "=threshold=60", "=threshold=200", "=planes=1:threshold=100"].map { |o| [f, "split[a][b];[b]hflip[c];[a][c]hysteresis" + o] } })
BRANCHES.concat(["gray", "yuv444p", "gbrp"].flat_map { |f| ["=d0=5:d1=6:d2=7", "=x=9:y=4:s0=-1:s1=-1:s2=-1:d0=250", "=x=3:y=2:s0=255:s1=255:s2=255:d0=1", "=x=500:d0=9"].map { |o| [f, "lut=c0=gt(val\\,100)*255:c1=gt(val\\,90)*255:c2=gt(val\\,80)*255,floodfill" + o] } })
BRANCHES.concat(["gray", "yuv420p", "yuv422p", "gbrp"].flat_map { |f| ["=mode=frame", "=mode=frame:parity=bff:interp=2p", "=mode=frame:rslope=5:redge=4:interp=6p", "=mode=frame:rslope=15:redge=0:ecost=50:mcost=20:dcost=0"].map { |o| [f, "estdif" + o] } })
# The filters that count pixels
BRANCHES.concat(["rgb24", "bgr24", "argb", "rgba", "abgr", "bgra"].flat_map { |f| ["", "=strength=1:intensity=1", "=.6:.02", "=strength=0:intensity=.5", "=.9:.9"].map { |o| [f, "histeq" + o] } })
BRANCHES.concat(["gray", "yuv420p", "yuv444p", "gbrp"].flat_map { |f| ["negate", "lut=val/3", "hflip"].flat_map { |second| ["", "=planes=1"].map { |o| [f, "split[a][b];[b]" + second + "[c];[a][c]midequalizer" + o] } } })
BRANCHES.concat(["gray", "yuv420p", "yuv422p", "yuv444p", "gbrp"].flat_map { |f| ["", "=level_height=50:scale_height=3", "=display_mode=overlay", "=display_mode=parade:components=5", "=colors_mode=blackonwhite", "=colors_mode=coloronwhite",
    "=colors_mode=blackoncolor:d=parade", "=colors_mode=grayoncolor", "=300:20:stack:linear:7"].select { |o| f != "gray" || !o.include?("components") }.map { |o| [f, "histogram" + o] } })
BRANCHES.concat(["gray", "yuv420p", "yuv422p", "yuv444p", "gbrp"].flat_map { |f| ["", "=mode=row", "=mirror=0:intensity=.5", "=display=overlay", "=display=parade:mode=row:mirror=0", "=intensity=1",
    *(f != "gray" ? ["=components=7", "=components=7:display=parade", "=components=7:mode=row", "=components=5:display=overlay", "=column:.1:1:stack:6"] : [])].map { |o| [f, "waveform" + o] } })
BRANCHES.concat(["yuv420p", "yuv422p", "yuv444p", "gbrp"].flat_map { |f| ["", "=intensity=.1", "=color", "=color2", "=mode=color3:intensity=.02", "=color5", "=x=2:y=1", *(["yuv444p", "gbrp"].include?(f) ? ["=color:x=0:y=2", "=color5:x=1:y=0"] : [])].map { |o| [f, "vectorscope" + o] } })
BRANCHES.concat(["yuv420p", "gray"].flat_map { |f| ["waveform", "histogram=level_height=60", "vectorscope=color"].select { |v| f != "gray" || v != "vectorscope=color" }.map { |v| [f, v + ",format=rgb24"] } })
# datascope: the numbers of the pixels, in every mode and pixel format, with the axes and part of a picture
BRANCHES.concat(["gray", "gbrp", "yuv420p", "yuv422p", "yuv444p", "yuv440p", "rgb24", "bgr24", "rgba", "bgra", "argb", "abgr", "bgr0", "gbrap", "yuva420p", "yuva422p", "yuva444p"].flat_map { |f| ["96x61", "101x72:mode=color:axis=1", "99x70:mode=color2:format=dec", "120x80:x=3:y=2:mode=color2:axis=1:opacity=.3", "64x48:components=10:format=dec:mode=color"].map { |o| [f, "datascope=s=" + o] } })
BRANCHES.concat([["yuv420p", "datascope=s=11x134:mode=color2"], ["rgba", "datascope=s=24x30:mode=color:axis=1"], ["yuv444p", "datascope=s=640x360:x=50:y=60"],
  ["rgb24", "datascope=s=200x100:components=4:opacity=1"]])
# The blurs that go by a second picture of the frame, which swscale makes, and what is the mean around a logo
BRANCHES.concat(["gray", "yuv420p", "yuv422p", "yuv444p", "yuv440p"].flat_map { |f| ["", "=2:.8", "=1.5:-.7", "=5:-1:0", "=.1:1", "=1:1:10", "=3:.5:-8", "=2:1:30:1:-1:-30", "=lr=4:ls=1:cr=.5:cs=.3:ct=3"].map { |o| [f, "smartblur" + o] } })
BRANCHES.concat(["yuv420p", "yuv422p", "yuv444p"].flat_map { |f| ["", "=2", "=4:2:100", "=.1:.1:.1", "=1.3:.7:5", "=lr=3:lpfr=2:ls=20:cr=1:cpfr=.3:cs=2"].map { |o| [f, "sab" + o] } })
# Conversions and scaling, with what follows the filters on the command line
SCALES = [["yuv420p", "scale=97:41"], ["yuv420p", "scale=iw*2:ih*2:flags=bilinear"], ["yuv420p", "scale=20:-2"], ["yuv420p", "scale=w=-4:h=in_h/2"],
    ["yuv420p", "scale=hd720:force_original_aspect_ratio=decrease,crop=100:80"], ["yuv422p", "scale=60:60:force_original_aspect_ratio=increase:force_divisible_by=8"],
    ["yuv420p", "scale=40x30,negate"], ["yuv420p", "scale=w=trunc(ih/3)*2:h=ow/a"], ["gbrp", "scale=33:0"], ["yuv420p", "format=gray,scale=30:30"], ["yuv420p", "scale=30:30,hflip,format=gray"],
    ["yuv420p", "scale=30:30,format=gbrp,negate=components=r"], ["yuv420p", "scale=31:30:flags=lanczos:param0=2,scale=50:50:flags=bicubic:param0=0:param1=0.75"],
    ["yuv420p", "scale=out_range=full,scale=40:40"], ["yuv420p", "scale=in_range=tv:out_range=pc,format=yuv444p,scale=31:29"], ["yuv420p", "scale=in_range=full,format=gbrp"],
    ["rgb24", "scale=out_color_matrix=bt709:flags=accurate_rnd+full_chroma_int,format=yuv444p"], ["yuv444p", "scale=in_color_matrix=bt709,format=gbrp"],
    ["yuv420p", "scale=50:44:in_color_matrix=bt2020:flags=+full_chroma_int,format=bgr24"], ["gbrp", "crop=52:66,scale=in_color_matrix=smpte240m,format=yuv420p,negate"],
    ["rgb24", "hflip,transpose=1,crop=20:21,negate,lutrgb=r=val/2"], ["bgr24", "lut=c0=val/2,vflip"], ["rgb24", "format=gbrp,erosion,format=rgb24"], ["bgr24", "format=rgb24"],
    ["yuv420p", "format=yuv422p|yuv420p"], ["yuv440p", "format=yuv420p"], ["yuv422p", "noformat=yuv420p|gray,hflip"], ["gray", "noformat=yuv420p"], ["yuv420p", "scale=40:30,noformat=gbrp"],
    ["yuv422p", "crop=52:66,format=rgb24"], ["yuv420p", "crop=52:66,format=bgr24"], ["yuv444p", "format=rgb24"], ["gray", "format=rgb24,format=gray"]].map { |f, c| [f, c, ""] }
SCALES.concat([["yuv420p", "", "-s 40x30"], ["yuv420p", "hflip", "-s 40x30 -pix_fmt gbrp"], ["gbrp", "crop=52:67", "-pix_fmt yuv420p -sws_flags area"],
  ["yuv420p", "scale=30:20,format=yuv444p", "-sws_flags bilinear+accurate_rnd"], ["yuv420p", "scale=30:20:flags=area", "-s 41x31 -sws_flags lanczos"]])
# (format, graph, size, the share of pixels that may be off by 1): the filters on spectra. An impulse of one pixel is the worst
# for convolve, which cuts off what is then near a whole number
IMPULSE = "split[a][b];[b]geq=lum='if(eq(X,32)*eq(Y,20),200,0)'[c];[a][c]convolve"
NEAR = [["gray", "fftdnoiz", [64, 40], 0.05], ["gray", "fftdnoiz=sigma=30:block=8:overlap=0.25", [64, 40], 0.01], ["yuv420p", "fftdnoiz=sigma=20:block=16:method=hard:amount=0.7", [80, 72], 0.01],
  ["yuva444p", "fftdnoiz=sigma=15:planes=9", [64, 48], 0.01], ["gbrp", "fftdnoiz=sigma=50:overlap=0.6", [64, 40], 0.01], ["gray", "fftfilt", [64, 40], 0.02],
  ["gray", "fftfilt=dc_Y=3:weight_Y='squish((Y+X)/100-1)'", [64, 40], 0.01], ["yuv420p", "fftfilt=weight_Y='lt(X,20)':weight_U=2", [60, 46], 0.01],
  ["yuv422p", "fftfilt=weight_Y='1+squish(1-(Y+X)/100)':dc_U=5", [53, 37], 0.01], ["gray", "split[a][b];[b]avgblur=3[c];[a][c]convolve", [64, 48], 0.01],
  ["yuv420p", "split[a][b];[b]vflip,avgblur=2[c];[a][c]convolve=planes=1:noise=0.1", [64, 48], 0.01], ["gbrp", "split[a][b];[b]negate[c];[a][c]convolve=planes=5", [32, 32], 0.01],
  ["gray", IMPULSE, [64, 40], 0.4], ["gray", "split[a][b];[b]crop=40:32,hflip[c];[a][c]xcorrelate", [64, 48], 0.01],
  ["gray", "split[a][b];[b]crop=16:12:20:30[c];[a][c]xcorrelate", [100, 75], 0.01], ["yuv420p", "split[a][b];[b]crop=64:48:10:20[c];[a][c]xcorrelate", [128, 96], 0.01]]
REFUSED = ["crop=10:10:n:0", "pp", "pp=hb", "pp=li/md", "pp=fd|x", "crop=100:10", "format=yuv420p|yuv444p", "scale=20:20:interl=1", "scale=20:20:eval=frame", "scale=20:20:flags=fast_bilinear",
  "scale=20:20:flags=area+bilinear", "scale=n+20:20", "scale=20:20:in_v_chr_pos=0", "scale=0-0/0:20", "scale=20*dar:20", "format=rgb24,limiter=9", "format=nv12", "noformat=gray|yuv420p",
  "scale=out_color_matrix=bt709,format=yuv444p", "format=yuv420p,scale=in_color_matrix=bt601:out_color_matrix=bt709", "negate=enable='gt(t,3)'", "transpose=1:passthrough=portrait",
  "split[a][b];[a][b]blend=all_mode=interpolate", "sobel=delta=-1", "eq=contrast=t", "median=2", "drawbox=w=t*10", "split[a][b];[b]transpose[c];[a][c]hstack",
  "format=yuv420p,format=yuva420p,split[a][b];[a][b]hstack", "format=yuv420p,format=yuva420p,split[a][b];[a][b]vstack", "boxblur=99", "shufflepixels", "shufflepixels=2:s=1",
  "shufflepixels=1:h=5:s=1", "pseudocolor=preset=viridis", "pseudocolor=i=1", "lut1d=none.cube", "format=yuv420p,setfield=tff,fieldorder=bff", "curves=vintage",
  "split[a][b];[a][b]blend=all_expr=X", "scroll=h=0.1", "swaprect=30:30:0:0:9:9", "swaprect=x1=n", "huesaturation", "split[a][b];[a][b]mix=weights=1 -1", "split[a][b];[a][b]framepack=frameseq",
  "split=3[a][b][c];[a][b][c]maskedclamp=300", "format=yuv422p,split[a][b];[a][b]premultiply", "removegrain=25", "format=rgb24,selectivecolor=reds=2", "pixscope",
  "scale=700:500,pixscope=x=1:y=1:w=50", "datascope=s=5000x20", "datascope=s=12x8:axis=1", "datascope=s=0x20", "datascope=mode=3", "pad=20:20", "split[a][b];[a][b]overlay=format=rgb",
  "split[a][b];[a]hflip", "[a]negate[a]", "overlay", "lut=c0=random(0)", "lut=c0=2k", "lut=c0=val+", "hflip=1", "crop=c=3", "convolution=0m='1 2 1':0mode=row",
  "convolution=0m='-1 0 0 0 0 0 0 0 0'", "lutyuv=y=val", "lut=c0=st(0\\,1)", "format=rgb24,colorkey", "alphaextract", "alphamerge", "split[a][b];[a][b]alphamerge",
  "format=bgra,format=yuva420p", "format=bgra,scale=20:20", "format=bgra,format=gbrap", "hqx=5", "format=bgra,hqx=5", "delogo", "delogo=0:5:9:9", "delogo=9:9:44:9", "delogo=t:5:9:9",
  "setsar=2,delogo=9:9:9:9", "edgedetect=low=.5:high=.4", "stereo3d", "format=rgb24,stereo3d", "format=yuv444p,stereo3d=sbsl:abl", "stereo3d=abl:al", "stereo3d=irl:chl", "stereo3d=sbsl:hdmi",
  "format=rgb24,lut3d=none.cube", "format=rgb24,lut3d=curve.cube", "format=yuv420p,yaepblur=30", "format=yuv444p,chromanr=sizew=90:sizeh=90", "format=yuv444p,chromanr=threy=9", "rotate=t",
  "rotate=.1:c=none", "rotate=.1:ow=0", "shear=.1:c=none", "shear=3", "perspective=0:0:9:9:9:9:9:9", "perspective=0:0:W:0:0:H:W/4:H/4", "perspective=eval=frame", "displace", "vignette",
  "vignette=dither=0:eval=frame", "vignette=dither=0:aspect=2", "deband=c=1", "noise=alls=9:allf=t", "noise=alls=101", "gradfun=60", "guided=eps=0", "guided=9", "format=yuv444p,chromakey",
  "format=yuv444p,colorspace=bt709", "format=yuv444p,colorspace=all=bt709:iall=bt709:dither=fsb", "format=yuv420p,colorspace=all=bt709:iall=bt2020", "colorspace=all=bt709:iall=bt2020", "geq",
  "geq=r=1", "geq=T", "geq=lum=9:r=9", "geq='sin(p(X,Y)*X)'", "geq='p(X,Y)/(p(X+1,Y)-9)'", "geq='sqrt(p(X,Y)-p(X+1,Y))'", "geq='lumsum(X,Y)'", "geq='pow(p(X,Y),X)'", "geq='p(0/0,Y)'",
  "geq=9:i=cubic", "format=rgb24,geq=r=1", "format=rgb24,split[a][b];[a][b]haldclut", "scale2ref", "deblock=block=4", "crop=49:40,deblock", "bilateral=sigmaR=0", "format=rgb24,bilateral",
  "format=rgb24,dblur", "bitplanenoise", "bitplanenoise=1:1,crop=1:1,bitplanenoise=1:1", "pp7", "crop=7:9,pp7=5", "crop=9:9,nlmeans=r=19", "nlmeans=r=19", "vaguedenoiser=type=bayes",
  "vaguedenoiser=0", "crop=4:4,vaguedenoiser", "owdenoise", "format=yuv420p,owdenoise=cs=0", "fftdnoiz=block=24", "fftdnoiz=prev=1", "fftdnoiz=window=hamming", "crop=36:40,fftdnoiz",
  "fftfilt=eval=frame", "fftfilt=weight_Y=N", "fftfilt=weight_Y='weight_Y(X,Y)'", "split[a][b];[a][b]convolve", "crop=64:48,split[a][b];[a][b]convolve=impulse=first",
  "split[a][b];[a][b]xcorrelate", "split[a][b];[a][b]deconvolve", "spp=3", "bm3d", "uspp", "format=rgb24,dctdnoiz=overlap=3", "format=rgb24,dctdnoiz=n=4", "format=rgb24,dctdnoiz=e=1",
  "dctdnoiz", "hqdn3d=1:2:3:4:5", "split[a][b];[a][b]morpho", "crop=1:9,split[a][b];[a][b]varblur", "split[a][b];[b]crop=3:3[c];[a][c]morpho=structure=first",
  "split[a][b];[b]crop=12:11[c];[a][c]morpho", "v360=e:eac", "v360=tetrahedron:e", "v360=out_stereo=sbs", "v360=alpha_mask=1", "v360=interp=lanczos", "v360=w=20", "v360=in_forder=rrudfb"]
REFUSED_FORMATS = [["gray", "exposure"], ["gbrp", "split[a][b];[a][b]multiply"], ["gbrp", "tonemap"], ["gbrpf32le", "negate"], ["gbrpf32le", "hflip"], ["gbrpf32le", "format=gbrp"], ["gbrp", "format=gbrpf32le"],
  ["gbrpf32le", "scale=20:20"], ["gbrpf32le", "tonemap=gamma"], ["gbrpf32le", "setparams=colorspace=bt709,tonemap"], ["gbrpf32le", "colorchannelmixer=pc=lum"]]
REFUSED_GRAPHS = ["nullsrc,format=gray[out]", "nullsrc,format=gray,negate[out]", "nullsrc,format=gray,geq=lum='p(X,Y)'[out]",
  "nullsrc,format=gbrp,geq=r=1:g=2[out]", "mandelbrot,format=gray[out]", "mandelbrot=maxiter=8,format=rgb24[out]", "colorspectrum=s=1x1[out]", "testsrc2[out]", "testsrc2,format=nv12[out]", "cellauto=s=8x8,format=gray[out]", "life=s=8x8,format=gray[out]",
  "life=s=8x8:seed=1:mold=3,format=gray[out]", "sierpinski,format=rgb24[out]", "gradients=c0=red:c1=blue[out]", "gradients=seed=1[out]", "testsrc,tmix[out]", "testsrc,fade=in:0:5[out]",
  "testsrc=s=48x40,format=yuv420p[c];[0:v][c]overlay[out]", "testsrc=s=48x40:r=30,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]",
  "[0:v]tmix[t];testsrc=s=48x40,format=yuv420p[c];[t][c]overlay=shortest=1[out]", "color[out]", "color,format=gray,fade=in:0:5[out]", "zoneplate=kt=1,format=yuv444p[out]",
  "color=s=20x20,format=yuv420p[c];[0:v][c]overlay[out]", "color=s=20x20:r=30,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]",
  "color=s=20x20:d=1,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]", "[0:v]tmix[t];color=s=20x20,format=yuv420p[c];[t][c]overlay=shortest=1[out]"]
REFUSED_COMMANDS = ["ffmpeg -i a.mp4 -vf format=gray,negate b.mp4", "ffmpeg -s 9x9 -i a -vf negate b", "ffmpeg -s 9x9 -pix_fmt gray -i a -s 0x3 b", "ffmpeg -s 9x9 -pix_fmt gray -i a -vf negate -pix_fmt nv12 b",
  "ffmpeg -s 9x9 -color_range pc -pix_fmt yuv420p -i a -s 3x3 b", "ffmpeg -s 9x9 -pix_fmt gray -i a -filter_complex scale=20:20 -sws_flags area b", "ffmpeg -s 9x9 -pix_fmt gray -i a -i c b",
  "ffmpeg -s 9x9 -pix_fmt gray -i a b c", "ffmpeg -s 9x9 -pix_fmt gray -i a -sws_flags fast_bilinear -s 20x20 b"]

# G, B, R: numbers about 0..1, and in some pixels one that is no number, infinite or large. Only one: of two NaNs, the one
# that comes out of a sum or a product is not the same in all the compilers' code.
def floats(rng, h, w)
  plain = [0.0, -0.0, 1.0, 1e-6, 1e-7, 10.0, 0.3, 1e-45]
  odd = [Float::NAN, Float::INFINITY, -Float::INFINITY, 1e30, -1e30]
  x = Array.new(3) { Array.new(h * w) { rng.rand * 3 - 1 } }
  x.each { |p| p.map! { |v| rng.rand < 0.3 ? plain.sample(random: rng) : v } }
  (h * w).times { |i| x[rng.rand(3)][i] = odd.sample(random: rng) if rng.rand < 0.3 }
  plain.first(w).each_with_index { |v, i| x.each { |p| p[i] = v } }
  x.map { |p| Arr.new("float32", [h, w], p.pack("e*")) }
end

# [size, path] of masks for removelogo: boxes, specks, one that is all logo and one that has none.
def logo_masks(folder)
  [[64, 48], [30, 22], [54, 38], [20, 16], [40, 30], [24, 26]].each_with_index.map do |(w, h), i|
    rng = Random.new(i)
    mask = Array.new(h * w, 0)
    [[0, 0], [h / 2, w / 3], [h / 4, w - 7]].each do |y, x|
      (y...[y + h / 3 + i, h].min).each { |r| (x...[x + w / 4 + i, w].min).each { |c| mask[r * w + c] = 17 + 40 * i } }
    end
    mask.map! { |v| rng.rand < 0.05 ? 200 : v } if i == 1
    mask.fill(i == 3 ? 255 : 16) if i == 3 || i == 5
    path = File.join(folder, "logo#{i}.pgm")
    File.binwrite(path, "P5\n#{w} #{h}\n255\n".b + mask.pack("C*"))
    [[w, h], path]
  end
end

# Chains of conversions and scaling with all flags, for frames of a random size.
def random_scales(r)
  formats = %w[gray yuv420p yuv422p yuv444p yuv440p gbrp rgb24 bgr24]
  Array.new(Integer(ENV.fetch("SCALES", "150"))) do
    size = [r.randint(8, 150), r.randint(8, 70)]
    parts = []
    r.randint(1, 3).times do
      kind = r.choice(%w[scale scale scale format plain])
      if kind == "scale"
        o = r.choice(["", "#{r.randint(8, 150)}:#{r.randint(8, 70)}", "iw:#{r.randint(8, 70)}", "#{r.randint(8, 150)}:ih", "#{r.randint(8, 100)}:-1"])
        o = o.empty? ? [] : [o]
        if r.random < 0.7
          flags = r.choice(%w[bicubic bilinear neighbor area bicublin gauss sinc lanczos spline experimental])
          o << "flags=#{flags}#{r.choice(['', '', '+accurate_rnd', '+bitexact', '+full_chroma_int', '+full_chroma_inp'])}"
        end
        [["in_range", %w[full limited]], ["out_range", %w[full limited]], ["in_color_matrix", %w[bt709 bt2020 fcc]]].each do |k, vs|
          o << "#{k}=#{r.choice(vs)}" if r.random < 0.15
        end
        parts << (o.empty? ? "scale" : "scale=#{o.join(':')}")
      elsif kind == "plain"
        parts << r.choice(%w[hflip negate crop=iw-2:ih-3])
      end
      parts << "format=#{r.choice(formats)}" if kind != "plain" && r.random < 0.7
    end
    [r.choice(formats), parts.join(","), "-vf", "", size]
  end
end

# The operators of the Ruby front end's filters with random options, two or three in a row, for frames of a random size.
def random_filters(r)
  n = ->(a, b) { r.randint(a, b) }
  x = ->(lo, hi) { format("%.3f", r.uniform(lo, hi)) }
  some = ->(names, value) { names.split.filter_map { |k| "#{k}=#{value.()}" if r.random < 0.5 }.join(":") }
  place = -> { r.choice([n.(-20, 90).to_s, "(W-w)/2", "ih-20", "iw/3", "0"]) }
  colour = -> { r.choice(["red", "0x123456", "#fedcba@0.3", "white@0.77", "navy@.5"]) }
  fmt = nil
  list = ->(k, &f) { Array.new(k, &f) }
  make = {
    "eq" => -> { some.("contrast brightness saturation gamma gamma_r gamma_g gamma_b gamma_weight", -> { x.(-1, 3) }) },
    "boxblur" => -> { "#{n.(0, 6)}:#{n.(0, 3)}:#{n.(0, 4)}:#{n.(0, 3)}" }, "avgblur" => -> { "#{n.(1, 30)}:#{n.(1, 15)}:#{n.(0, 30)}" },
    "unsharp" => -> { "#{n.(1, 7) * 2 + 1}:#{n.(1, 5) * 2 + 1}:#{x.(-2, 5)}:#{n.(1, 5) * 2 + 1}:#{n.(1, 5) * 2 + 1}:#{x.(-2, 5)}" },
    "erosion" => -> { "#{n.(0, 255)}:#{n.(0, 99)}:#{n.(0, 300)}" }, "dilation" => -> { "#{n.(0, 255)}:#{n.(0, 99)}:#{n.(0, 300)}" },
    "inflate" => -> { "#{n.(0, 9)}:#{n.(0, 300)}" }, "deflate" => -> { "#{n.(0, 9)}:#{n.(0, 300)}" },
    "prewitt" => -> { "#{n.(1, 15)}:#{x.(0, 3)}:#{x.(-60, 60)}" }, "roberts" => -> { "15:#{x.(0, 9)}:#{x.(-60, 60)}" }, "scharr" => -> { "7:#{x.(0, 3)}:#{x.(-60, 60)}" },
    "kirsch" => -> { "15:#{x.(0, 1)}:#{x.(-60, 60)}" }, "sobel" => -> { "15:#{x.(0, 3)}" }, "pixelize" => -> { "#{n.(1, 40)}:#{n.(1, 40)}:#{r.choice(%w[avg min max])}" },
    "pad" => -> { "iw+#{n.(0, 30)}:ih+#{n.(0, 30)}:#{n.(0, 15)}:#{n.(0, 15)}:#{colour.()}" },
    "fillborders" => -> { "#{n.(0, 9)}:#{n.(0, 9)}:#{n.(0, 9)}:#{n.(0, 9)}:#{r.choice('smear mirror fixed reflect wrap fade'.split)}:#{colour.()}" },
    "chromashift" => -> { list.(4) { n.(-9, 9).to_s }.join(":") + r.choice([":wrap", ""]) },
    "rgbashift" => -> { list.(6) { n.(-9, 9).to_s }.join(":") + ":0:0" + r.choice([":wrap", ""]) },
    "field" => -> { r.choice(%w[top bottom]) },
    "il" => -> { "#{r.choice('nid'.chars)}one:#{r.choice('id'.chars)}".gsub("ione", "i").gsub("done", "d") + r.choice(["", ":ls=1", ":cs=1"]) },
    "drawbox" => -> { "#{n.(-9, 40)}:#{n.(-9, 40)}:#{n.(0, 50)}:#{n.(0, 50)}:#{r.choice([colour.(), 'invert'])}:#{n.(1, 9)}" },
    "drawgrid" => -> { "#{n.(-9, 40)}:#{n.(-9, 40)}:#{n.(3, 50)}:#{n.(3, 50)}:#{r.choice([colour.(), 'invert'])}:#{n.(1, 5)}" },
    "hue" => -> { "h=#{x.(-400, 400)}:s=#{x.(-10, 10)}:b=#{x.(-10, 10)}" }, "colorcorrect" => -> { list.(4) { x.(-1, 1) }.join(":") + ":" + x.(-3, 3) },
    "colormatrix" => -> { r.sample(%w[bt709 fcc bt601 smpte240m bt2020], 2).join(":") },
    "colorlevels" => -> { some.("rimin gimin bimin romin bomin", -> { x.(0, 0.4) }) + ":gimax=" + x.(0.5, 1) },
    "curves" => -> { "all='0/#{x.(0, 1)} #{x.(0.1, 0.4)}/#{x.(0, 1)} #{x.(0.5, 0.9)}/#{x.(0, 1)} 1/#{x.(0, 1)}':interp=#{r.choice(%w[natural pchip])}" },
    "colorchannelmixer" => -> { some.("rr rg rb gr gg gb br bg bb", -> { x.(-2, 2) }) }, "colorbalance" => -> { some.("rs gs bs rm gm bm rh gh bh", -> { x.(-1, 1) }) },
    "vibrance" => -> { "#{x.(-2, 2)}:#{x.(-3, 3)}:#{x.(-3, 3)}:#{x.(-3, 3)}:alternate=#{n.(0, 1)}" },
    "colorcontrast" => -> { "#{x.(-1, 1)}:#{x.(-1, 1)}:#{x.(-1, 1)}:#{x.(0, 1)}:#{x.(0, 1)}:#{x.(0, 1)}:#{x.(0, 1)}" },
    "removegrain" => -> { list.(3) { n.(0, 24).to_s }.join(":") }, "cas" => -> { x.(0, 1) }, "scroll" => -> { "hpos=#{x.(0, 1)}:vpos=#{x.(0, 1)}" },
    "swaprect" => -> { "#{n.(1, 40)}:#{n.(1, 30)}:#{n.(0, 60)}:#{n.(0, 60)}:#{n.(0, 60)}:#{n.(0, 60)}" },
    "colortemperature" => -> { "#{n.(1000, 40000)}:#{x.(0, 1)}:#{x.(0, 1)}" },
    "colorize" => -> { "#{x.(0, 360)}:#{x.(0, 1)}:#{x.(0, 1)}:#{x.(0, 1)}" }, "chromahold" => -> { "#{colour.()}:#{x.(0.01, 0.6)}:#{x.(0, 0.5)}" },
    "huesaturation" => lambda {
      "#{x.(-180, 180)}:#{x.(-1, 1)}:#{x.(-1, 1)}:#{r.sample('rygcbm'.chars, n.(1, 6)).join('+')}:#{x.(0, 9)}:#{x.(0, 1)}:#{x.(0, 1)}:#{x.(0.1, 1)}:#{n.(0, 1)}"
    },
    "selectivecolor" => lambda {
      r.choice(["absolute:", "relative:"]) + r.sample("reds yellows greens cyans blues magentas whites neutrals blacks".split, n.(1, 9)).map { |k| "#{k}=#{list.(4) { x.(-1, 1) }.join(' ')}" }.join(":")
    },
    "colorkey" => -> { "#{colour.()}:#{x.(0.01, 0.8)}:#{x.(0, 0.5)}" }, "colorhold" => -> { "#{colour.()}:#{x.(0.01, 0.8)}:#{x.(0, 0.5)}" },
    "lumakey" => -> { "#{x.(0, 1)}:#{x.(0, 0.5)}:#{x.(0, 0.5)}" },
    "hsvkey" => -> { "#{x.(-360, 360)}:#{x.(-1, 1)}:#{x.(-1, 1)}:#{x.(0.01, 1)}:#{x.(0, 1)}" }, "hsvhold" => -> { "#{x.(-360, 360)}:#{x.(-1, 1)}:#{x.(-1, 1)}:#{x.(0.01, 1)}:#{x.(0, 1)}" },
    "despill" => -> { "#{n.(0, 1)}:#{x.(0, 1)}:#{x.(0, 1)}:#{x.(-3, 3)}:#{x.(-3, 3)}:#{x.(-3, 3)}:#{x.(-2, 2)}:#{n.(0, 1)}" },
    "monochrome" => -> { "#{x.(-1, 1)}:#{x.(-1, 1)}:#{x.(0.1, 10)}:#{x.(0, 1)}" },
    "chromanr" => -> { "#{x.(1, 200)}:#{n.(1, 6)}:#{n.(1, 6)}:#{n.(1, 7)}:#{n.(1, 7)}:distance=#{n.(0, 1)}" }, "yaepblur" => -> { "#{n.(0, 12)}:#{n.(0, 15)}:#{n.(1, 5000)}" },
    "edgedetect" => -> { "#{x.(0.3, 1)}:#{x.(0, 0.3)}:mode=#{r.choice(%w[wires colormix canny])}" },
    "maskfun" => -> { "#{n.(0, 255)}:#{n.(0, 255)}:#{n.(0, 15)}:#{n.(0, 255)}:#{n.(0, 255)}" },
    "normalize" => -> { "#{colour.()}:#{colour.()}:0:#{x.(0, 1)}:#{x.(0, 1)}" },
    "delogo" => -> { "#{n.(1, 30)}:#{n.(1, 30)}:#{n.(1, 30)}:#{n.(1, 30)}:#{n.(0, 1)}" },
    "stereo3d" => -> { list.(2) { r.choice("sbsl sbsr abl abr irl irr icl icr".split) }.join(":") }, "lut3d" => -> { "interp=#{n.(0, 4)}" }, "alphaextract" => -> { "" },
    "rotate" => -> { "#{x.(-7, 7)}:#{n.(9, 90)}:#{n.(9, 90)}:#{colour.()}:#{n.(0, 1)}" }, "shear" => -> { "#{x.(-2, 2)}:#{x.(-2, 2)}:#{colour.()}:#{n.(0, 1)}" },
    "lenscorrection" => -> { "#{x.(0, 1)}:#{x.(0, 1)}:#{x.(-1, 1)}:#{x.(-1, 1)}:#{n.(0, 1)}:#{colour.()}" },
    "perspective" => -> { "0 0 W 0 0 H W H".split.map { |a| "#{a}+#{n.(-9, 9)}" }.join(":") + ":#{n.(0, 1)}:#{n.(0, 1)}" },
    "vignette" => -> { "#{x.(0, 1.6)}:w*#{x.(0, 1)}:h*#{x.(0, 1)}:#{n.(0, 1)}:dither=0" },
    "deband" => -> { list.(4) { x.(0.01, 0.5) }.join(":") + ":#{n.(-20, 20)}:#{x.(-6, 6)}:#{n.(0, 1)}" },
    "noise" => -> { "#{n.(0, 9999)}:#{n.(1, 100)}:#{r.choice(['p', 'u', 'u+p', ''])}" },
    "gradfun" => -> { "#{x.(0.51, 30)}:#{n.(4, 32)}" }, "guided" => -> { "#{n.(1, 8)}:#{x.(0.001, 1)}:#{n.(0, 1)}:#{n.(2, 9)}:planes=#{n.(0, 15)}" },
    "chromakey" => -> { "#{colour.()}:#{x.(0.01, 0.6)}:#{x.(0, 0.5)}" },
    "colorspace" => lambda {
      v = (["bt470m bt470bg bt601-6-525 bt709 smpte240m bt2020"] * 2 + ["tv pc", "yuv420p yuv422p yuv444p", "bradford vonkries identity"]).map { |s| r.choice(s.split) }
      format("%s:iall=%s:range=%s:format=%s:wpadapt=%s", *v)
    },
    "geq" => lambda {
      texts = [-> { "p(X+#{x.(-9, 9)},Y*#{x.(0.3, 2)})" }, -> { "p(X,Y)*#{x.(0, 2)}+X*#{x.(-1, 1)}" }, -> { "p(X+p(X,Y)/#{n.(9, 99)},Y)" },
               -> { "if(gt(p(X,Y),p(#{n.(0, 40)},Y)),p(Y,X),p(X,Y)*#{x.(0, 1)})" }, -> { "mod(p(X,Y)*X,#{n.(2, 300)})" },
               -> { "abs(p(X-#{x.(0, 3)},Y)-p(X,Y+#{x.(0, 3)}))*#{x.(0, 2)}" }, -> { "p(X,Y)*gauss((X-W/2)/#{n.(9, 30)})*#{x.(1, 3)}" }].map(&:call)
      chosen = r.choice(texts.map { |t| fmt[0] != "g" || fmt == "gray" ? "'#{t}'" : "r='#{t}':g='#{t}+9'" })
      "#{chosen}:i=#{n.(0, 1)}"
    },
    "bilateral" => -> { "#{x.(0, 60)}:#{x.(0.001, 1)}:#{n.(0, 15)}" }, "dblur" => -> { "#{x.(0, 360)}:#{x.(0, 40)}:#{n.(0, 15)}" },
    "deblock" => -> { "#{n.(0, 1)}:#{8 * n.(1, 3)}:#{x.(0, 1)}:#{x.(0, 0.5)}:#{x.(0, 0.5)}:#{x.(0, 0.5)}:#{n.(0, 15)}" },
    "bitplanenoise" => -> { "#{n.(1, 8)}:1" }, "pp7" => -> { "#{n.(1, 64)}:#{n.(0, 2)}" }, "nlmeans" => -> { "#{x.(1, 30)}:#{n.(0, 9)}:#{n.(0, 9)}:#{n.(0, 7)}:#{n.(0, 7)}" },
    "vaguedenoiser" => -> { "#{x.(0.1, 60)}:#{n.(0, 2)}:#{n.(1, 6)}:#{x.(0, 100)}:#{n.(0, 15)}" }, "owdenoise" => -> { "#{n.(8, 16)}:#{x.(0, 40)}:#{x.(0, 40)}" },
    "v360" => lambda {
      parts = [r.choice(KINDS), r.choice(KINDS), r.choice("near line lagrange9 cubic sp16".split), n.(9, 90), n.(9, 70)]
      extra = [
        some.("yaw pitch roll", -> { x.(-180, 180) }), some.("h_flip v_flip d_flip ih_flip iv_flip in_trans out_trans in_stereo", -> { n.(0, 1) }), some.("h_offset v_offset", -> { x.(-1, 1) }),
        some.("in_pad out_pad", -> { x.(0, 0.1) }), some.("fin_pad fout_pad", -> { n.(0, 3) }), some.("in_frot out_frot", -> { r.choices("0123".chars, k: 6).join }),
        some.("in_forder out_forder", -> { r.sample("rludfb".chars, 6).join }), some.("h_fov v_fov ih_fov iv_fov", -> { x.(10, 300) }),
        r.choice(["", "", "d_fov=" + x.(10, 300), "id_fov=" + x.(10, 300)]), "rorder=" + r.choices("ypr".chars, k: 3).join
      ]
      "#{parts.join(':')}:#{extra.reject(&:empty?).join(':')}"
    },
    "median" => -> { "" }, "hflip" => -> { "" }, "transpose" => -> { "" }
  }
  Array.new(Integer(ENV.fetch("FILTERS", "250"))) do
    fmt = r.choice(%w[gray yuv420p yuv422p yuv444p yuv440p gbrp gbrp rgb24 bgr24 rgba bgra argb gbrap yuva420p yuva444p])
    has = make.keys.select { |k| V::FFmpeg::FILTERS.fetch(k, [[fmt]])[0].include?(fmt) }
    text = r.choices(has, k: n.(1, 3)).map { |k| [k, make[k].()].reject(&:empty?).join("=") }.join(",")
    if (fmt != "rgb24" && !fmt[0, 5].include?("a") && r.random < 0.3) || (fmt == "gray" && r.random < 0.3)
      tails = ["blend=all_mode=#{r.choice(MODES)}:all_opacity=#{x.(0, 1)}", "maskedthreshold=#{n.(0, 99)}", "hstack", "vstack",
               "mix=weights=#{x.(-1, 2)} #{x.(0.2, 2)}:scale=#{x.(0, 1)}", "limitdiff=#{x.(0, 1)}:#{x.(0, 5)}", "framepack=#{r.choice(%w[tab sbs lines columns])}",
               "overlay=#{place.()}:#{place.()}:format=#{fmt[0...-1]}"]
      text = "split[a][b];[b]#{text}[c];[a][c]" + r.choice(tails)
    end
    [fmt, text, "-filter_complex", "", [n.(16, 90), n.(16, 70)]]
  end
end

def command(fmt, w, h, graph, option = "-vf", after = "")
  out = graph.end_with?("[out]") ? ["-map", "[out]"] : []
  # with several threads these two read rows of another width than the frame's, if the filter makes a new frame (6.1.1)
  # and chromakey starts anew behind the edge in each part,
  # and pseudocolor starts at a row of the other plane that is none of its own, unless the threads' parts are even
  out += ["-filter_threads", "1", "-filter_complex_threads", "1"] if graph.match?(/vibrance|colorlevels|pseudocolor|chromakey/)
  graph = graph.empty? ? [] : [option, graph]
  ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", fmt, "-s", "#{w}x#{h}", "-i", "-", *graph, *out, *after.split, "-f", "rawvideo", "-"]
end

def ffmpeg(cmd, input)
  out, err, status = Open3.capture3(FFMPEG, *cmd.drop(1), stdin_data: input, binmode: true)
  [out, err, status.success?]
end

def shapes_of(fmt, w, h) = V::FFmpeg::Frame.new(fmt, w, h).shape

def noise(rng, shape) = Arr.new("uint8", shape, rng.bytes(shape.inject(:*)))

def ends_of(x) = Arr.new("uint8", x.shape, x.bytes.unpack("C*").map { |v| v < 128 ? 0 : 255 }.pack("C*"))

# the frames of a model's moving sources, whose images are its inputs behind the `skip` of the videos
def drawn_frames(model, sources, skip)
  planes = sources.flat_map(&:next)
  planes.zip(model.graph.inputs.drop(skip)).map do |b, v|
    Arr.new("uint8", v.dims[1] == 1 ? v.dims[2..] : v.dims[1..], b)
  end
end

def models(cmd, like)
  [V::FFmpeg.to_model(cmd, like: like), V::FFmpeg.to_model(cmd, like: like, custom: true)]
end

NINE = [[20, 90, 200, 7], [24, 93, 196, 7], [230, 200, 40, 9], [20, 90, 200, 8], [130, 120, 110, 7], [140, 128, 100, 7], [0, 0, 0, 0],
        [255, 255, 255, 255], [128, 122, 114, 7]].map { |p| p.pack("C*") }.freeze

def against(like, maybe, kase)
  fmt, graph, option, after, (w, h) = kase
  cmd = command(fmt, w, h, graph, option, after)
  begin
    model, custom = models(cmd, like)
  rescue V::Error => e
    return maybe.include?(kase) ? nil : e.message
  end
  rng = Random.new(w * h)
  if fmt == "gbrpf32le" # the bits, which a comparison of numbers would not see in NaNs and zeros
    x = floats(rng, h, w)
    out, err, ok = ffmpeg(cmd, x.map(&:bytes).join)
    got = [by_ort(model, x), by_code(model, x), by_ort(custom, x)]
    return "ffmpeg, ONNX Runtime and the code differ: #{err[-200..] || err}" if !ok || !standard(model) || got.any? { |g| g.map(&:bytes).join != out }

    return ""
  end
  x = shapes_of(fmt, w, h).map { |s| noise(rng, s) }
  x = [] unless model.graph.inputs.any? { |i| i.name.start_with?("x") } # sources alone read no video
  x = x.map { Arr.u8([256, 256], (0...65536).map { |i| i % 256 }) } if [h, w] == [256, 256]
  if FEW.include?([fmt, graph]) # nine colours, of which some are near others
    px = Array.new(h * w) { NINE[rng.rand < 0.7 ? 0 : rng.rand(9)] }
    (h / 2 * w...h * w).each { |i| px[i] = NINE[rng.rand(9)] }
    x = [Arr.new("uint8", [h, w, 4], px.join)]
  end
  x = x.map { |p| ends_of(p) } if w.odd? && maybe.include?(kase) # the greatest differences between neighbours
  out, err, ok = ffmpeg(cmd, x.map(&:bytes).join)
  x += drawn_frames(model, V::FFmpeg.drawn(model), x.size) # the models of moving sources read their frames too
  got = by_ort(model, x)
  flat = got.map(&:bytes).join
  return "#{flat.bytesize} pixels against #{out.bytesize}, #{err[-200..] || err}" unless ok && flat == out

  standard(model) && same(by_code(model, x), got) && same(by_ort(custom, x), got) ? "" : "code, or custom operators"
end

def moving(like, kase)
  graph, frames = kase
  cmd = command("gray", 16, 16, graph + "[out]", "-filter_complex", "-frames:v #{frames}")
  model, custom = models(cmd, like)
  want, err, ok = ffmpeg(cmd, "\0".b * 256)
  out = +"".b
  sources = V::FFmpeg.drawn(model)
  frames.times do |k|
    x = drawn_frames(model, sources, 0)
    got = by_ort(model, x)
    return "code, or custom operators, at frame #{k}" if [0, frames - 1].include?(k) && !(same(by_code(model, x), got) && same(by_ort(custom, x), got))

    out << got.map(&:bytes).join
  end
  ok && out == want && standard(model) ? "" : "#{out.bytesize} bytes against #{want.bytesize}, #{err[-200..] || err}"
end

# The filters of the frequency domain, whose Fourier transforms are not av_tx's: within 1 of ffmpeg, on pictures of noise and
# of waves; the compiled code and the custom operators make what ONNX Runtime makes of the model, to the bit
def near(like, kase)
  fmt, graph, (w, h), most = kase
  cmd = command(fmt, w, h, graph, graph.include?("[") ? "-filter_complex" : "-vf")
  model, custom = models(cmd, like)
  rng = Random.new(w * h)
  shapes = shapes_of(fmt, w, h)
  waves = shapes.map do |s|
    Arr.u8(s, (0...s[0]).flat_map { |y| (0...s[1]).map { |i| (128 + 100 * Math.sin(i / 7.0) * Math.cos(y / 5.0) + rng.rand(17) - 8).clamp(0, 255).to_i } })
  end
  [shapes.map { |s| noise(rng, s) }, waves].each do |x|
    out, err, ok = ffmpeg(cmd, x.map(&:bytes).join)
    got = by_ort(model, x)
    flat = got.map(&:bytes).join
    return "#{flat.bytesize} pixels against #{out.bytesize}, #{err[-200..] || err}" unless ok && flat.bytesize == out.bytesize

    off = flat.bytes.zip(out.bytes).map { |a, b| (a - b).abs }
    share = off.count(&:positive?).to_f / off.size
    return "off by up to #{off.max}, #{format('%.4f', share)} of the pixels" if off.max > 1 || share > most
    return "code, or custom operators" unless standard(model) && same(by_code(model, x), got) && same(by_ort(custom, x), got)
  end
  ""
end

def said(value) = value.is_a?(Array) && value[0] == :raised ? value[1] : value

def cases_of_commands
  cases = COMMANDS.map { |f, c| [f, c, "-vf", "", [53, 67]] } + GRAPHS.map { |f, c| [f, c, "-filter_complex", "", [53, 67]] }
  cases += SCALES.map { |f, c, after| [f, c, "-vf", after, [53, 67]] }
  # an image of two rows on the way: the second thread needs all of them at once
  cases << ["bgr24", "scale=15:-1:flags=sinc+full_chroma_int,scale=27:-1:flags=spline,format=yuv444p,scale=iw:70:flags=sinc,format=yuv420p", "-vf", "", [62, 10]]
  # what the native code once had wrong: a row that another stage of the same row still needed, and a table read at what a table has
  cases << ["gray", "pixelize=9:6:max,removegrain=2", "-vf", "", [44, 32]]
  cases << ["yuv444p", "split[a][b];[b]chromahold=red:.3:.1[c];[a][c]blend=all_mode=phoenix:all_opacity=.4", "-filter_complex", "", [40, 30]]
  # a table of a float between 0 and 1
  cases << ["rgb24", "colorchannelmixer=rr=1.836:rb=1.284:gr=1.662:gb=-0.688:br=-0.968:bb=1.192,colorbalance=bs=0.749:rm=-0.182:rh=-0.085," \
                     "colorlevels=bimin=0.261:romin=0.338:gimax=0.774", "-vf", "", [39, 45]]
  # one row of colours has the shape of a plane of 3 or 4 columns: the generated code once took it for that
  cases += [["rgb24", "negate"], ["rgb24", "histeq"], ["rgba", "hflip"], ["bgr24", "datascope=s=40x1"]].map { |f, c| [f, c, "-vf", "", [40, 1]] }
  # pixscope: a frame of 640x480 and more, the scope in the middle, at the edges and under its window
  cases += [["yuv420p", "", [640, 480]], ["yuv420p", "=x=0:y=0:w=80:h=80:o=1", [641, 481]], ["yuv420p", "=x=1:y=1:wx=.5:wy=1:w=1:h=3", [650, 490]],
            ["yuv422p", "=x=.3:y=.7:w=13:h=5:o=0", [643, 483]], ["yuv444p", "=x=.9:y=.1:w=14:h=20:o=.8", [640, 480]],
            ["yuv440p", "=x=.11:w=9:h=9:wx=.333", [645, 481]], ["gray", "=w=3:h=2", [640, 480]], ["gbrp", "=x=.7:y=.4", [641, 480]],
            ["rgb24", "=x=.2:w=8", [640, 480]], ["bgr0", "=y=.8", [640, 480]], ["rgba", "=x=.6:y=.6:w=11:h=11", [640, 481]],
            ["argb", "=wx=0:wy=0", [642, 480]], ["yuva420p", "=x=.25:y=.25:wx=.25:wy=.25", [640, 480]], ["gbrap", "=w=33:h=40", [640, 480]]]
           .map { |f, o, s| [f, "pixscope" + o, "-vf", "", s] }
  # one pixel: all operands of an addition had one element, and the result the shape of the number. A waveform of rows that have
  # at most one or two pixels of a value: a count that its range did not say, and no model had a cast from it
  cases += [["gray", "negate", "-vf", "", [1, 1]], ["rgb24", "negate", "-vf", "", [1, 1]], ["gray", "waveform", "-vf", "", [40, 1]], ["gray", "waveform=display=overlay", "-vf", "", [40, 2]]]
  # pp's deinterlacers: at heights of 6 or 7 past a multiple of 8 the library reads lines left over from the block before
  cases += %w[li md fd lb l5 ci].product([["gray", [33, 16]], ["gray", [24, 22]], ["yuv420p", [48, 30]], ["yuv422p", [48, 23]], ["yuv440p", [19, 38]], ["gbrp", [27, 31]], ["yuv444p", [48, 68]]])
             .map { |k, (f, size)| [f, "pp=#{k}", "-vf", "", size] }
  cases += ["pp=subfilters=linblenddeint|y", "pp=fd|n", "pp=li|nochrom/-li/md|c", "pp=-ci"].map { |c| ["yuv420p", c, "-vf", "", [48, 46]] }
  cases += logo_masks($masks = Dir.mktmpdir("masks")).map { |size, path| ["yuv420p", "removelogo=#{path}", "-vf", "", size] }
  cases += FLOAT.map { |c| ["gbrpf32le", c, "-vf", "", [53, 67]] }
  cases += SOURCED.map { |f, c| [f, c, "-filter_complex", "-frames:v 1", [16, 16]] } + MIXED.map { |f, c| [f, c, "-filter_complex", "", [48, 40]] }
  cases += (WRITTEN + WARPED).map { |f, c| [f, c, "-vf", "", SIZE] } + BRANCHES.map { |f, c| [f, c, "-filter_complex", "", SIZE] }
  cases += PAIRS.map { |f, c| [f, c, "-filter_complex", "", [256, 256]] } + FEW.map { |f, c| [f, c, "-vf", "", [200, 150]] }
  seed = Integer(ENV.fetch("SEED", "4"))
  maybe = random_scales(PyRandom.new(seed)) + random_filters(PyRandom.new(seed))
  [cases + maybe, maybe]
end

def commands
  like = V::FFmpeg.probe(FFMPEG)
  have = Open3.capture3(FFMPEG, "-hide_banner", "-filters")[0].split.to_set
  cases, maybe = cases_of_commands
  maybe = maybe.to_set
  has = ->(graph) { V::FFmpeg::T.parse_graph(graph).all? { |chain| chain.all? { |f| have.include?(f[0]) } } }
  left = cases.reject { |c| has.(c[1]) }
  puts "#{left.size} commands have filters that this ffmpeg was built without" unless left.empty?

  only = ENV["ONLY"] && Regexp.new(ENV["ONLY"])
  cases = cases.select { |c| has.(c[1]) && (!only || only.match?(c[1])) }
  moves = MOVING.select { |c| have.include?(c[0].split("=")[0].split(",")[0]) && (!only || only.match?(c[0])) }
  nears = NEAR.select { |c| has.(c[1]) && (!only || only.match?(c[1])) }
  $stderr.puts "commands: #{moves.size} moving, #{nears.size} near, #{cases.size} others" if ENV["VERBOSE"]

  moves.zip(pool(moves) { |c| moving(like, c) }).each { |(graph, frames), why| expect("#{graph}, #{frames} frames", said(why) == "", said(why)) }
  nears.zip(pool(nears) { |c| near(like, c) }).each { |(fmt, graph, size, _), why| expect("#{fmt} #{size} #{graph}, within 1", said(why) == "", said(why)) }
  no = 0
  cases.zip(pool(cases) { |c| against(like, maybe, c) }).each do |(fmt, graph, _, after, size), why|
    why = said(why)
    if why.nil?
      no += 1
    else
      expect("#{fmt} #{size} #{graph} #{after}", why == "", why)
    end
  end
  puts "#{no} of #{maybe.size} random chains have no model"
  FileUtils.rm_rf($masks)

  to_model = ->(cmd, **more) { V::FFmpeg.to_model(cmd, **more) }
  REFUSED.each { |text| refused("the filters #{text}") { to_model.(command("gray", 53, 67, text)) } }
  REFUSED_FORMATS.each { |f, text| refused("#{f}: #{text}") { to_model.(command(f, 53, 67, text)) } }
  REFUSED_GRAPHS.each { |text| refused("the graph #{text}") { to_model.(command("yuv420p", 48, 40, text, "-filter_complex")) } }
  refused("transpose of 4:2:2") { to_model.(command("yuv422p", 53, 67, "transpose")) }
  REFUSED_COMMANDS.each { |text| refused(text) { to_model.(text) } }
  m = to_model.("ffmpeg -y -i in.mp4 -an -filter:v 'format=gray, negate' -c:v libx264 -crf 20 out.mp4", size: [40, 30])
  x = noise(Random.new(7), [30, 40])
  want = [Arr.new("uint8", x.shape, x.bytes.unpack("C*").map { |v| 255 - v }.pack("C*"))]
  expect("a command without the size", same(by_ort(m, [x]), want))
  m = to_model.("ffmpeg -f lavfi -i testsrc2=s=40x30:r=5 -vf format=gray,negate out.mp4")
  expect("the size of a source", same(by_ort(m, [x]), want))
end

# --- OpenCV

# cv2's functions, by peer.py, on Arr: a constant is its name there.
module Cv2
  def self.const_missing(name) = "cv2.#{name}"

  def self.arr(v, dtype = "uint8")
    return v unless v.is_a?(Array)
    return Arr.new(dtype, [v.size, v[0].size], v.flatten.pack(dtype == "uint8" ? "C*" : "e*")) if v[0].is_a?(Array)

    v
  end

  def self.call(fn, *args, **kw)
    got = peer.cv(fn, *args, **kw).map { |a| a.is_a?(Peer::Array_) ? Arr.of(a) : a }
    got.size == 1 ? got[0] : got
  end

  %w[threshold flip rotate copyMakeBorder GaussianBlur blur boxFilter add subtract absdiff bitwise_and bitwise_or bitwise_xor bitwise_not
     min max transpose getStructuringElement inRange cvtColor split resize].each do |fn|
    define_singleton_method(fn) { |*args, **kw| call(fn, *args, **kw) }
  end
  def self.LUT(a, table) = call("LUT", a, Arr.u8([table.size], table))
  def self.merge(list) = call("merge", list)
  def self.filter2D(a, depth, kernel) = call("filter2D", a, depth, arr(kernel, "float32"))
  def self.erode(a, kernel, **kw) = call("erode", a, arr(kernel), **kw)
  def self.dilate(a, kernel, **kw) = call("dilate", a, arr(kernel), **kw)
  def self.morphologyEx(a, op, kernel, **kw) = call("morphologyEx", a, op, arr(kernel), **kw)
end

# Arr's `~`, `T`, `[]` and `channel` are those of an OpenCV::Image.

def functions
  k5 = Array.new(5) { Array.new(5, 1) }
  sharp = [[0, -1, 0], [-1, 5, -1], [0, -1, 0]]
  table = Random.new(3).bytes(256).bytes
  quarter = sharp.map { |row| row.map { |v| v / 4.0 } }
  one = {
    "threshold" => ->(cv, a) { cv.threshold(a, 99.0, 255, cv::THRESH_BINARY)[1] },
    "threshold between" => ->(cv, a) { cv.threshold(a, 99.5, 200, cv::THRESH_BINARY_INV)[1] },
    "LUT" => ->(cv, a) { cv.LUT(a, table) }, "flip" => ->(cv, a) { cv.flip(a, -1) }, "not" => ->(_, a) { ~a },
    "rotate" => ->(cv, a) { cv.rotate(a, cv::ROTATE_90_CLOCKWISE) }, "rotate left" => ->(cv, a) { cv.rotate(a, cv::ROTATE_90_COUNTERCLOCKWISE) },
    "rotate half" => ->(cv, a) { cv.rotate(a, cv::ROTATE_180) }, "T" => ->(_, a) { a.T },
    "cut" => ->(_, a) { a[3...40, (-1..0).step(-1)][(-1..0).step(-1), 5...-4] },
    "border" => ->(cv, a) { cv.copyMakeBorder(a, 1, 2, 3, 4, cv::BORDER_REFLECT_101) }, "gaussian" => ->(cv, a) { cv.GaussianBlur(a, [3, 3], 0) },
    "blur" => ->(cv, a) { cv.blur(a, [5, 5]) }, "box" => ->(cv, a) { cv.boxFilter(a, -1, [3, 3]) },
    "sharpen" => ->(cv, a) { cv.filter2D(a, -1, sharp) }, "filter2D" => ->(cv, a) { cv.filter2D(a, -1, quarter) },
    "erode" => ->(cv, a) { cv.erode(a, nil) }, "dilate" => ->(cv, a) { cv.dilate(a, k5, iterations: 2) },
    "add 40" => ->(cv, a) { cv.add(a, 40) }, "subtract from 200" => ->(cv, a) { cv.subtract(200, a) }, "absdiff 90" => ->(cv, a) { cv.absdiff(a, 90) },
    "and 240" => ->(cv, a) { cv.bitwise_and(a, 240) }, "min 77" => ->(cv, a) { cv.min(a, 77) }, "max 77" => ->(cv, a) { cv.max(77, a) },
    "unsharp" => ->(cv, a) { cv.add(a, cv.subtract(a, cv.GaussianBlur(a, [5, 5], 0))) },
    "two outputs" => ->(cv, a) { [cv.erode(a, nil), cv.dilate(cv.blur(a, [3, 3]), nil)] },
    "one twice" => ->(cv, a) { [cv.erode(a, nil)] * 2 }, "nothing" => ->(_, a) { a },
    "document" => ->(cv, a) { cv.threshold(cv.absdiff(cv.dilate(a, k5), cv.GaussianBlur(a, [5, 5], 0)), 30, 255, cv::THRESH_BINARY_INV)[1] },
    "stage of a stage" => ->(cv, a) { cv.max(cv.flip(cv.blur(a, [7, 7]), 0), cv.transpose(cv.erode(cv.transpose(a), k5))) }
  }
  %w[ERODE DILATE OPEN CLOSE GRADIENT TOPHAT BLACKHAT].each do |op|
    one[op] = ->(cv, a) { cv.morphologyEx(a, cv.const_get("MORPH_#{op}"), cv.getStructuringElement(cv::MORPH_RECT, [3, 3]), iterations: 2) }
  end
  two = %w[add subtract absdiff max min bitwise_and bitwise_or bitwise_xor].to_h { |n| [n, ->(cv, a, b) { cv.public_send(n, a, b) }] }
  two["motion"] = lambda { |cv, a, b|
    cv.dilate(cv.threshold(cv.absdiff(cv.GaussianBlur(a, [5, 5], 0), cv.GaussianBlur(b, [5, 5], 0)), 25, 255, cv::THRESH_BINARY)[1], nil)
  }
  [one, two]
end

COLOUR_CODES = %w[BGR2GRAY RGB2GRAY GRAY2BGR BGR2RGB BGR2YCrCb RGB2YCrCb YCrCb2BGR YCrCb2RGB BGR2HSV RGB2HSV BGR2HSV_FULL RGB2HSV_FULL
                  BGR2YUV RGB2YUV YUV2BGR YUV2RGB].freeze

# Functions of an image of three channels.
def colour_functions
  skin = ->(cv, a) { cv.morphologyEx(cv.inRange(cv.cvtColor(a, cv::COLOR_BGR2HSV), [0, 40, 60], [25, 180, 255]), cv::MORPH_OPEN, nil) }
  luma = lambda do |cv, a|
    y, cr, cb = cv.split(cv.cvtColor(a, cv::COLOR_BGR2YCrCb))
    cv.cvtColor(cv.merge([cv.GaussianBlur(y, [5, 5], 0), cr, cb]), cv::COLOR_YCrCb2BGR)
  end
  out = {
    "nothing" => ->(_, a) { a }, "blur" => ->(cv, a) { cv.GaussianBlur(a, [5, 5], 0) }, "a channel" => ->(_, a) { a.channel(1) },
    "a part of one" => ->(_, a) { a.channel(2)[3...40, 5..] }, "cut" => ->(_, a) { a[3...40, (-1..0).step(-1)] }, "T" => ->(cv, a) { cv.transpose(a) },
    "erode" => ->(cv, a) { cv.erode(~a, nil) }, "threshold" => ->(cv, a) { cv.threshold(a, 99, 255, cv::THRESH_BINARY)[1] },
    "border" => ->(cv, a) { cv.copyMakeBorder(a, 1, 2, 3, 4, cv::BORDER_REFLECT_101) }, "max" => ->(cv, a) { cv.max(a, cv.blur(a, [3, 3])) },
    "subtract" => ->(cv, a) { cv.subtract(a, cv.flip(a, 1)) }, "grey" => ->(cv, a) { cv.cvtColor(cv.cvtColor(a, cv::COLOR_BGR2GRAY), cv::COLOR_GRAY2BGR) },
    "skin" => skin, "luma" => luma, "grey and small" => ->(cv, a) { cv.resize(cv.cvtColor(a, cv::COLOR_BGR2GRAY), [24, 31]) },
    "thumbnail" => ->(cv, a) { a.shape[0] == 66 ? cv.cvtColor(cv.resize(cv.GaussianBlur(a, [3, 3], 0), [26, 33], interpolation: cv::INTER_AREA), cv::COLOR_BGR2RGB) : a },
    "in range" => ->(cv, a) { cv.inRange(a, [10, 20, 30], [200, 255, 99]) }, "a colour and its grey" => ->(cv, a) { [cv.flip(a, 0), cv.cvtColor(a, cv::COLOR_RGB2GRAY)] }
  }
  COLOUR_CODES.each { |k| out[k] = ->(cv, a) { cv.cvtColor(a, cv.const_get("COLOR_#{k}")) } unless k.start_with?("GRAY") }
  out
end

INTERPOLATION_NAMES = %w[INTER_NEAREST INTER_LINEAR INTER_CUBIC INTER_AREA INTER_LANCZOS4 INTER_LINEAR_EXACT INTER_NEAREST_EXACT].freeze

# [name, function, images]: every interpolation, up and down, by whole and other factors.
def resizing(r)
  out = []
  Integer(ENV.fetch("SIZES", "60")).times do |i|
    kind = INTERPOLATION_NAMES[i % 7]
    next if %w[INTER_CUBIC INTER_LANCZOS4].include?(kind)

    h, w, dh, dw = Array.new(4) { r.random < 0.5 ? r.choice([1, 2, 7, 16, 33, 64, 65, 90, 200]) : r.randint(2, 200) }
    h, w = dh * r.randint(1, 5), dw * r.randint(1, 5) if (kind == "INTER_AREA" && (h > dh || w > dw)) || r.random < 0.2
    x = noise(Random.new(i), i % 3 == 0 && [h, dh].min > 1 ? [h, w, 3] : [h, w])
    size = [dw, dh]
    f = ->(cv, a) { cv.resize(a, size, interpolation: cv.const_get(kind)) }
    out << ["#{kind} #{x.shape} to #{dw}x#{dh}", f, [x]]
  end
  out
end

def traced(both)
  both.arity == 2 ? ->(a) { both.(V::OpenCV, a) } : ->(a, b) { both.(V::OpenCV, a, b) }
end

def opencv
  cv = V::OpenCV
  one, two = functions
  a = check_images(Random.new(7), 67, 53)[0]
  every = Arr.u8([256, 256], (0...65536).map { |i| i % 256 }) # with its transpose, all pairs
  run = lambda do |(name, both, images)|
    f = traced(both)
    want = both.(Cv2, *images)
    want = [want] unless want.is_a?(Array)
    shapes = images.map(&:shape)
    bytes = cv.trace(f, *shapes)
    ok = standard(bytes) && same(by_ort(bytes, images), want)
    begin
      code = same(by_code(V::Define.parsed(bytes), images), want)
    rescue V::Error => e
      name, code = "#{name}: #{e.message}", false
    end
    [name, ok, same(by_ort(cv.trace(f, *shapes, custom: true), images), want), code]
  end
  cases = one.map { |n, f| [n, f, [a]] } + two.map { |n, f| [n, f, [every, every.T]] }
  b = noise(Random.new(8), [66, 52, 3])
  cases += colour_functions.map { |n, f| ["#{n} of colours", f, [b]] } + resizing(PyRandom.new(6))
  cases.zip(pool(cases) { |c| run.(c) }).each do |(name, _, _), got|
    next expect("cv2 #{name}", false, got[1]) if got[0] == :raised

    got[0].then { |n| ["lowered", "custom", "code"].zip(got.drop(1)).each { |how, ok| expect("cv2 #{n} (#{how})", ok) } }
  end

  template = (0...65536).map { |i| [0, i >> 8, i & 255].pack("CCC") }.join
  colours = +"".b
  256.times do |red|
    slice = template.dup
    (0...65536).each { |i| slice.setbyte(3 * i, red) }
    colours << slice
  end
  all = Arr.new("uint8", [4096, 4096, 3], colours)
  COLOUR_CODES.each do |k|
    next if k.start_with?("GRAY")

    got = cv.jit(->(x) { cv.cvtColor(x, cv.const_get("COLOR_#{k}")) }).(all.bytes, all.shape)
    want = Cv2.cvtColor(all, Cv2.const_get("COLOR_#{k}"))
    expect("#{k} of all colours", got.size == 1 && got[0] == want.bytes)
  end

  fast = cv.jit(traced(one["document"]), 3)
  [a, a[0...40, nil], a].each do |x|
    expect("jit", fast.(x.bytes, x.shape) == [one["document"].(Cv2, x).bytes])
  end
  size = [40, 40]
  third = Array.new(3) { Array.new(3, 1.0 / 9) }
  {
    "a kernel that is no square" => ->(v) { cv.blur(v, [3, 5]) }, "a sigma" => ->(v) { cv.GaussianBlur(v, [5, 5], 1.5) },
    "a size without a form" => ->(v) { cv.GaussianBlur(v, [9, 9], 0) }, "thirds" => ->(v) { cv.filter2D(v, -1, third) },
    "a step" => ->(v) { v[(0..-1).step(2)] }, "a cross" => ->(v) { cv.erode(v, [[0, 1, 0], [1, 1, 1], [0, 1, 0]]) },
    "sizes" => ->(v) { cv.add(v, v[0...9]) }, "pixels" => ->(v) { v.sum }, "a constant border" => ->(v) { cv.copyMakeBorder(v, 1, 1, 1, 1, 0) },
    "a fraction" => ->(v) { cv.add(v, 0.5) }, "cubic" => ->(v) { cv.resize(v, [20, 20], interpolation: cv::INTER_CUBIC) },
    "area of broken factors" => ->(v) { cv.resize(v, [30, 30], interpolation: cv::INTER_AREA) }, "colours of grey" => ->(v) { cv.cvtColor(v, 6) },
    "broken sizes" => ->(v) { cv.resize(v, nil, 0.33, 0.33) }, "two channels" => ->(v) { cv.merge([v, v]) }
  }.each do |name, f|
    # an image has no pixels to read: there is no method for it
    refused(name, name == "pixels" ? NoMethodError : V::Error) { cv.trace(f, size) }
  end
  refused("a number and colours") { cv.trace(->(v) { cv.add(v, 9) }, [40, 40, 3]) }
  refused("two channels in") { cv.trace(->(v) { v }, [40, 40, 2]) }
end

# --- The generated code

# noise, the greatest sums (and most of the clipping) and every value
def check_images(rng, h, w)
  [noise(rng, [h, w]), Arr.u8([h, w], Array.new(h * w) { rng.rand(2) * 255 }), Arr.u8([h, w], (0...h * w).map { |i| i % 256 })]
end

def ffmpeg_gray(x, chain)
  h, w = x.shape
  out, err, status = Open3.capture3(FFMPEG, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "#{w}x#{h}", "-i", "-", "-vf", chain,
                                    "-pix_fmt", "gray", "-f", "rawvideo", "-", stdin_data: x.bytes, binmode: true)
  raise "#{FFMPEG} #{chain}: #{err}" unless status.success?

  out
end

# The table ffmpeg makes of a lut expression, read off a ramp.
def ff_table(expr) = "table #{ffmpeg_gray(Arr.u8([16, 16], (0..255).to_a), "lut=c0=#{expr}").bytes.join(' ')}"

# How this ffmpeg reads past the right edge in `convolution`
def ff_border
  @ff_border ||= { 19 => "ffmpeg", 18 => "reflect101" }.fetch(ffmpeg_gray(Arr.u8([8, 20], (0...20).to_a * 8), "convolution=0m='0 0 0 0 0 1 0 0 0'").getbyte(4 * 20 + 19))
end

# Whether `rdiv` does anything
def ff_reads_rdiv
  return @ff_rdiv if defined?(@ff_rdiv)

  @ff_rdiv = ffmpeg_gray(Arr.u8([8, 8], [100] * 64), "convolution=0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25").getbyte(4 * 8 + 4) == 50
end

# ours for a square matrix of ffmpeg's convolution; rdiv as ffmpeg takes it when it is not given
def ff_conv(matrix, rdiv = nil, bias = 0)
  m = matrix.split.map(&:to_i)
  r = (Integer.sqrt(m.size) - 1) / 2
  f = V.f32(rdiv && ff_reads_rdiv ? rdiv : 1.0 / (m.sum.zero? ? 1 : m.sum))
  num, den = f.to_r.then { |q| [q.numerator, q.denominator] }
  "ff.convolution #{ff_border} #{r} #{num} #{den.bit_length - 1} #{bias * den} #{matrix}"
end

def ffmpeg_cases(h, w)
  one = [ff_conv(outer([1, 2, 1])), ff_conv(outer([1, 1, 1])), ff_conv(outer([1, 2, 3, 2, 1])), ff_conv(outer([1, 4, 6, 4, 1])), ff_conv(outer([1] * 7)),
         ff_conv("0 -1 0 -1 5 -1 0 -1 0"), ff_conv("1 0 -1 2 0 -2 1 0 -1", nil, 128), ff_conv("-2 -1 0 -1 1 1 0 1 2"), ff_conv("1 2 1 0 0 0 -1 -2 -1", 0.25, 7),
         ff_conv(outer([1, 2, 1]), 0.1, 3)]
  one += ["negate", "hflip", "vflip", "ff.erosion", "ff.dilation"]
  one += ["val*0.8+7", "255-val*0.5", "val*val/255", "clip(val\\,16\\,235)", "val*1.7-40"].map { |e| ff_table(e) }
  one.map { |ours| [ours] } + [["transpose"], ["crop 3 4 #{h - 5} #{w - 9}"], ["negate", "hflip", ff_table("val*0.8+7"), "ff.erosion", "ff.dilation", "vflip", one[2]]]
end

# the filters of check.rb's cases against cv2
def cv_cases(rng)
  out = [["negate"]]
  [[100, 255], [0, 200], [254, 17]].each { |t, m| %w[binary binary_inv trunc tozero tozero_inv].each { |k| out << ["threshold #{k} #{t} #{m}"] } }
  out << ["table #{rng.bytes(256).bytes.join(' ')}"] << ["vflip"] << ["hflip"] << ["transpose"]
  %w[reflect101 reflect replicate wrap].each { |k| out << ["border #{k} 3 5 7 2"] }
  [3, 5].each { |n| out << ["cv.gaussian #{n}"] }
  [1, 2, 3].each { |r| out << ["cv.blur #{r}"] << ["cv.erode #{r}"] << ["cv.dilate #{r}"] }
  [["0 -1 0 -1 5 -1 0 -1 0", 1], ["1 0 -1 2 0 -2 1 0 -1", 2], [outer([1, 2, 1]), 16], ["1 1 1 1 1 1 1 1 0", 8]].each { |k, d| out << ["cv.filter2d 1 #{d} #{k}"] }
  out << ["hflip", "negate", "cv.gaussian 5", "cv.erode 1", "vflip"]
end

# Filters in a row that fit, and give their size on the way.
def chain(r, h, w)
  out = []
  r.randint(1, 6).times do
    k = r.randrange(12)
    if k == 0 && [h, w].min > 6
      y, x = r.randrange(3), r.randrange(3)
      h, w = h - y - r.randrange(3), w - x - r.randrange(3)
      out << "crop #{y} #{x} #{h} #{w}"
    elsif k == 1
      t, b, a, c = Array.new(4) { r.randrange(4) }
      if [h, w].min > 4
        out << "border #{r.choice(%w[reflect101 reflect replicate wrap])} #{t} #{b} #{a} #{c}"
        h, w = h + t + b, w + a + c
      end
    elsif k == 2
      out << "transpose"
      h, w = w, h
    elsif k == 3
      out << "table #{Array.new(256) { r.randrange(256).to_s }.join(' ')}"
    elsif k == 4 && [h, w].min > 4
      m = Array.new(9) { r.randint(-9, 9) }
      out << "cv.filter2d 1 #{2**r.randrange(6)} #{m.join(' ')}"
    elsif [h, w].min > 8
      out << r.choice(["negate", "hflip", "vflip", "cv.gaussian 3", "cv.gaussian 5", "cv.blur #{r.randint(1, 3)}", "ff.erosion", "ff.dilation",
                       "cv.erode #{r.randint(1, 3)}", "cv.dilate #{r.randint(1, 3)}", "threshold tozero 90 0"])
    end
  end
  out
end

def model_of_filters(size, filters) = V::Define.parsed(V::Define.build(size, filters))

def code
  r = PyRandom.new(11)
  rng = Random.new(7)
  x = check_images(rng, 67, 50)
  cases = [["cv.gaussian 5"] * 4, ["vflip", "cv.blur 3", "vflip", "cv.erode 2"], ["cv.blur 1", "border wrap 3 3 3 3"]].map { |f| [f, check_images(rng, 67, 50)] }
  cases += cv_cases(rng).map { |ours| [ours, x] }
  cases += ffmpeg_cases(67, 50).map { |ours| [ours, x] }
  Integer(ENV.fetch("CHAINS", "90")).times do
    h, w = r.choice([[1, 1], [9, 200], [40, 17], [67, 50], [130, 33], [11, 11]])
    cases << [chain(r, h, w), check_images(rng, h, w)]
  end

  run = lambda do |(i, (filters, images))|
    begin
      model = model_of_filters(images[0].shape, filters)
    rescue V::Error => e # a random kernel without an exact QLinearConv, or an image that got too small
      return [filters, nil, e.message]
    end
    how = X86 ? BUILDS.keys[i % BUILDS.size] : "this machine"
    begin
      f = V::Host.load(model, i % 5 + 1, BUILDS[how] || V::Host::FLAGS)
    rescue V::Error => e
      return [filters, false, e.message]
    end
    [filters, images.all? { |img| same(kernel_run(f, [img]), by_ort(model, [img]).first(1)) }, how]
  end
  skipped = 0
  numbered = cases.each_with_index.map { |c, i| [i, c] }
  numbered.zip(pool(numbered) { |c| run.(c) }).each do |(_, (filters, _)), got|
    next expect("code #{filters.map { |f| f[0, 40] }}", false, got[1]) if got[0] == :raised

    _, ok, how = got
    if ok.nil?
      skipped += 1
    else
      expect("code (#{how}) #{filters.map { |f| f[0, 40] }}", ok, how)
    end
  end
  puts "#{skipped} of #{cases.size} chains have no model"

  rng = Random.new(7)
  plain = -> { [noise(rng, [40, 640]), ends_of(noise(rng, [40, 640]))] }
  pipe = ->(text, fmt = "gray") { V::FFmpeg.to_model("ffmpeg -s 640x40 -pix_fmt #{fmt} -i a -vf #{text} #{'-f rawvideo ' if fmt != 'gray'}b") }
  edg = ->(model, threads = 1, flags = V::Host::FLAGS) { V::Host.load(model, threads, [*flags, "-D__EDG__"]) }
  # The rows that are written in parts for nfcc (__EDG__), by any C compiler. pp7's: arithmetic of 16 bits, cut off from
  # its wide end. What does not fit 16 bits (the products of the end) is not to be cut there
  ["pp7=5", "pp7=40:hard"].each do |text|
    model = pipe.(text)
    expect("#{text} is written in parts", V::Host.render(model).include?("void m"), "no part of 16 bits")
    f = edg.(model)
    plain.().each { |p| expect("#{text} in parts", same(kernel_run(f, [p]), by_ort(model, [p]).first(1))) }
  end

  # Rows that read computed places, whose loops of 32-bit lanes are written without the narrow casts: rotate's blend
  # in 32-bit words, shear's in floats, deband's places
  ["rotate=.1", "shear=shx=0.1:shy=0.05", "deband"].each do |text|
    model = pipe.(text)
    expect("#{text} is written in parts", V::Host.render(model).include?("int32_t j"), "no computed places")
    f = edg.(model)
    plain.().each { |p| expect("#{text} in parts", same(kernel_run(f, [p]), by_ort(model, [p]).first(1))) }
  end

  # Asm with 32- or 64-byte registers ends with vzeroupper: nfcc's scalar code is SSE's own, at half speed while the
  # upper halves are in use (shear's gathers were)
  asm = V::Host.render(pipe.("deband")).scan(/__asm__ volatile\((.*?)\);/m).map(&:first)
  wide = asm.select { |a| a.include?("ymm") || a.include?("zmm") }
  expect("asm ends with vzeroupper", !wide.empty? && wide.all? { |a| a.include?("vzeroupper") }, "one does not")

  # chromanr's mask rows: sums of 16 bits, cut off from their end in floats
  model = pipe.("chromanr", "yuv420p")
  expect("chromanr is written in parts", V::Host.render(model).include?("void m"), "no part of 16 bits")
  planes = [[40, 640], [20, 320], [20, 320]].map { |s| noise(rng, s) }
  expect("chromanr in parts", same(kernel_run(edg.(model), planes), by_ort(model, planes)))

  # Picks in asm (__EDG__) and in intrinsics, with AVX2: a block of 16 is taken from two windows of 16 bytes. chromanr reads
  # its chroma shifted and held at the edges: every second place fits them, every third does not and is a byte at a time
  if X86
    [2, 3].each do |step|
      model = pipe.("chromanr=sizew=12:sizeh=4:stepw=#{step}", "yuv420p")
      expect("stepw=#{step} picks", V::Host.render(model).include?("IMAGE_PICK(uint8_t"), "no pick")
      want = by_ort(model, planes)
      [[], ["-D__EDG__"]].each do |e|
        got = kernel_run(V::Host.load(model, 1, [*BUILDS["AVX2"], *e]), planes)
        expect("stepw=#{step} picked #{e}", same(got, want))
      end
    end
  end

  one = V::Onnx.model(V::Onnx.graph([V::Onnx.node("Relu", ["x"], ["y"])], "g", [V::Define.image("x", [9, 9])], [V::Define.image("y", [9, 9])]), { "" => V::OPSET }, 8)
  refused("an operator that is not known") { V::Host.render(one) }
  refused("custom operators") { V::Host.render(V::Define.parsed(V::Define.build_custom([9, 9], ["negate"]))) }
end

# Each part in a process of its own: forking after a compiled kernel has used OpenMP can hang.
def main(which)
  parts = { "commands" => method(:commands), "opencv" => method(:opencv), "code" => method(:code) }
  which = parts.keys if which.empty?
  count = bad = 0
  which.each do |name|
    part = parts.fetch(name)
    read, write = IO.pipe
    pid = fork do
      read.close
      part.()
      PEERS[Process.pid]&.close
      write.puts "#{$count} #{$bad}"
      $stdout.flush
      exit!(0)
    end
    write.close
    got = read.read.split.map(&:to_i)
    Process.wait(pid)
    abort "#{name}: #{$?}" unless $?.success? && got.size == 2
    count += got[0]
    bad += got[1]
  end
  puts "#{count - bad} of #{count} checks of the front ends and the generated code hold (#{which.join(' and ')})"
  exit(bad.zero? ? 0 : 1)
end

main(ARGV.dup) if $PROGRAM_NAME == __FILE__
