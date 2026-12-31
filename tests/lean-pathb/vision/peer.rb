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
