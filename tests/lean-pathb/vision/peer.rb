# frozen_string_literal: true
# ONNX Runtime and OpenCV through peer.py. An array is a Peer::Array_: NumPy's dtype name, the shape, and the bytes (a binary
# String, row-major). One process for each object, so one for each thread of a test.
require "json"
require "fileutils"
require "tmpdir"

class Peer
  Array_ = Struct.new(:dtype, :shape, :bytes)
  class Error < StandardError; end

  def initialize(python = ENV.fetch("PYTHON", "python3"))
    @dir = Dir.mktmpdir("peer")
    @io = IO.popen([{ "PYTHONDONTWRITEBYTECODE" => "1" }, python, File.join(__dir__, "peer.py")], "r+")
    at_exit { close }
  end

  def close
    @io.close unless @io.closed?
    FileUtils.rm_rf(@dir)
  end

  def have?(mod) = ask(op: "have", module: mod)["have"]

  # model: a path, or the model's bytes. feeds: {name => Array_}.
  def run(model, feeds, library: nil, threads: 0)
    model = put_bytes(model.b) if model.encoding == Encoding::BINARY && model.include?("\0")
    ask(op: "run", model:, feeds: feeds.to_h { |k, v| [k, put(v)] }, library:, threads:, dir: @dir)["outputs"].map { |a| take(a) }
  end

  # cv("cvtColor", image, "cv2.COLOR_BGR2GRAY")
  def cv(fn, *args, **kwargs)
    conv = ->(a) { a.is_a?(Array_) ? put(a) : a.is_a?(Array) ? a.map { |x| conv.(x) } : a }
    ask(op: "cv", fn:, args: args.map { |a| conv.(a) }, kwargs: kwargs.transform_values { |a| conv.(a) }, dir: @dir)["outputs"]
      .map { |a| a.is_a?(Hash) ? take(a) : a }
  end

  # As run, and the median milliseconds of n runs of it: [outputs, ms]
  def time_run(model, feeds, n:, library: nil, threads: 0)
    model = put_bytes(model.b) if model.encoding == Encoding::BINARY && model.include?("\0")
    said = ask(op: "time_run", model:, feeds: feeds.to_h { |k, v| [k, put(v)] }, library:, threads:, n:, dir: @dir)
    [said["outputs"].map { |a| take(a) }, said["ms"]]
  end

  # A result of a step of a Program. prog[1] of a step that answers a tuple picks one.
  Ref = Struct.new(:ref, :pick) do
    def [](i) = Ref.new(ref, i)
  end

  # Records the calls of OpenCV functions that a block makes on it, for peer.py to run them there in one go (and time them).
  class Program
    attr_reader :steps

    def initialize(count)
      @count, @steps = count, []
    end

    def respond_to_missing?(*) = true

    def method_missing(fn, *args, **kwargs)
      @steps << [fn.to_s, args, kwargs]
      Ref.new(@count + @steps.size - 1, nil)
    end
  end

  # f.(program, *images) calls OpenCV functions on the program -> [results, median ms of n runs or nil]
  def cv_program(f, images, n: 0, threads: 0)
    prog = Program.new(images.size)
    got = f.(prog, *images.each_index.map { |i| Ref.new(i, nil) })
    conv = lambda do |a|
      case a
      when Ref then { ref: a.ref, pick: a.pick }
      when Array_ then put(a)
      when Array then a.map { |x| conv.(x) }
      else a
      end
    end
    steps = prog.steps.map { |fn, args, kw| [fn, args.map { |a| conv.(a) }, kw.transform_values { |a| conv.(a) }] }
    said = ask(op: "cvprog", inputs: images.map { |a| put(a) }, steps:, outputs: (got.is_a?(Array) ? got : [got]).map { |a| conv.(a) },
               n:, threads:, dir: @dir)
    [said["outputs"].map { |a| take(a) }, said["ms"]]
  end

  # The frames of a video for frames.rb: [plane, ...] for each frame. kind: "video" or "telecined".
  def video(kind, shapes, n, seed, repeats: false)
    planes = ask(op: "video", kind:, shapes:, n:, seed:, repeats:, dir: @dir)["outputs"].map { |a| take(a) }
    split = planes.map do |a|
      size = a.bytes.bytesize / a.shape[0]
      Array.new(a.shape[0]) { |i| Array_.new(a.dtype, a.shape[1..], a.bytes.byteslice(i * size, size)) }
    end
    split[0].zip(*split[1..])
  end

  private

  def put_bytes(bytes)
    @n = (@n || 0) + 1
    path = File.join(@dir, "in#{@n}")
    File.binwrite(path, bytes)
    path
  end

  def put(a) = { dtype: a.dtype, shape: a.shape, path: put_bytes(a.bytes) }

  def take(a)
    bytes = File.binread(a["path"])
    File.delete(a["path"])
    Array_.new(a["dtype"], a["shape"], bytes)
  end

  def ask(**q)
    @io.puts(JSON.generate(q))
    said = JSON.parse(@io.gets || raise(Error, "peer.py ended"))
    raise Error, said["error"] if said["error"]

    said
  end
end
