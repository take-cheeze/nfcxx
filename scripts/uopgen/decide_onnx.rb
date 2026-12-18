# A policy network as an ONNX model, run by the UOp infrastructure (docs/notes/uop-decide.md).
#
#   Net -> ONNX      Onnx.write(net, path): x[1, F] -> MatMul, Add, Tanh, MatMul, Add -> logits[1, A] (opset 17, float32, no dependencies:
#                    the protobuf is written here)
#   ONNX -> program  OnnxPolicy.load(path): onnx2graph (scripts/uopgen/onnx2graph.cpp: hir::Graph::from_onnx lowered to UOps, with the
#                    weights) -> Renderer (the host C renderer of render.rb) -> cc -shared -> dlopen (Fiddle) -> nfcuop_run
# so the policy a compiler consults is the same model any ONNX consumer runs, executed by nfcuop's own C rendering.
require "digest"
require "fiddle"
require "fileutils"
require "json"
require "open3"
require "stringio"
require_relative "decide"
require_relative "render"

module UopGen
  module Decide
    module Onnx
      module_function

      def varint(n)
        out = +"".b
        loop do
          b = n & 0x7f
          n >>= 7
          out << (n.zero? ? b : b | 0x80).chr
          break if n.zero?
        end
        out
      end

      def field(num, wire, payload) = varint(num << 3 | wire) + payload
      def int(num, v) = field(num, 0, varint(v))
      def bytes(num, s) = (s = s.b; field(num, 2, varint(s.bytesize) + s))
      def str(num, s) = bytes(num, s)

      def tensor(name, dims, values)
        dims.map { |d| int(1, d) }.join.b + int(2, 1) + str(8, name) + bytes(9, values.pack("e*"))
      end

      def value_info(name, dims)
        shape = dims.map { |d| bytes(1, int(1, d)) }.join
        str(1, name) + bytes(2, bytes(1, int(1, 1) + bytes(2, shape)))
      end

      def node(op, ins, outs, name) = ins.map { |i| str(1, i) }.join + outs.map { |o| str(2, o) }.join + str(3, name) + str(4, op)

      # The model of a Net: logits = (tanh(x W1 + b1)) W2 + b2.
      def model(net)
        f, h, a = net.n_features, net.hidden, net.n_actions
        w1 = net.w1.transpose.flatten    # [F, H]
        w2 = net.w2.transpose.flatten    # [H, A]
        nodes = [node("MatMul", %w[x w1], %w[xw], "mm1"), node("Add", %w[xw b1], %w[pre], "add1"), node("Tanh", %w[pre], %w[act], "tanh"),
                 node("MatMul", %w[act w2], %w[hw], "mm2"), node("Add", %w[hw b2], %w[logits], "add2")]
        graph = nodes.map { |n| bytes(1, n) }.join + str(2, "policy") +
                [tensor("w1", [f, h], w1), tensor("b1", [h], net.b1), tensor("w2", [h, a], w2), tensor("b2", [a], net.b2)].map { |t| bytes(5, t) }.join +
                bytes(11, value_info("x", [1, f])) + bytes(12, value_info("logits", [1, a]))
        int(1, 8) + str(2, "nfcxx uopgen") + bytes(7, graph) + bytes(8, str(1, "") + int(2, 17))
      end

      def write(net, path) = File.binwrite(path, model(net))
    end

    # A trained network, run as a program the UOp infrastructure rendered.
    class OnnxPolicy
      ROOT = File.expand_path("../..", __dir__)
      MAGIC_CACHE = {}

      attr_reader :source

      def self.load(path, cc: ENV.fetch("CC", "cc")) = new(path, cc)

      def initialize(path, cc)
        tool = File.join(ROOT, "build/onnx2graph")
        out, st = Open3.capture2e(File.join(ROOT, "scripts/uopgen/build_onnx2graph.sh"), tool)
        raise "building onnx2graph: #{out}" unless st.success?
        json, err, st = Open3.capture3(tool, "--weights", path)
        raise "onnx2graph #{path}: #{err}" unless st.success?
        doc = JSON.parse(json)
        graph = Graph.load(StringIO.new(json))
        @n_features = graph.nodes.find { |u| u.op == "VAR" && u.name == "x" }.shape.last
        @n_actions = graph.roots.first.shape.last
        @inputs = graph.inputs
        @weights = @inputs.map do |name|
          next nil if name == "x"
          b = doc.fetch("buffers").fetch(name)
          b["data"].map(&:to_f).pack("e*")
        end
        @source = Renderer.new(graph).run.source
        lib = File.join(cache_dir, "policy-#{Digest::SHA256.hexdigest(@source)[0, 16]}.so")
        unless File.exist?(lib)
          c = lib.sub(/\.so\z/, ".c")
          File.write(c, @source)
          _, e, st = Open3.capture3(cc, "-O2", "-w", "-shared", "-fPIC", "-o", lib, c, "-lm")
          raise "compiling the policy: #{e.lines.first(3).join}" unless st.success?
        end
        @run = Fiddle::Function.new(Fiddle::Handle.new(lib)["nfcuop_run"], [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP], Fiddle::TYPE_INT)
        @in = Fiddle::Pointer.malloc(@n_features * 4)
        @out = Fiddle::Pointer.malloc(@n_actions * 4)
        @bufs = @weights.map { |w| w && (p = Fiddle::Pointer.malloc(w.bytesize); p[0, w.bytesize] = w; p) }
        @bufs[@inputs.index("x")] = @in
        @in_table = Fiddle::Pointer.malloc(8 * @inputs.size)
        @in_table[0, 8 * @inputs.size] = @bufs.map { |b| [b.to_i].pack("J") }.join
        @out_table = Fiddle::Pointer.malloc(8)
        @out_table[0, 8] = [@out.to_i].pack("J")
      end

      def cache_dir = (d = File.join(ROOT, "build/decide-policies"); FileUtils.mkdir_p(d); d)

      # The logits of the features, computed by the rendered program.
      def logits(x)
        raise ArgumentError, "decide: #{x.size} features given a model of #{@n_features}" unless x.size == @n_features
        @in[0, @n_features * 4] = x.pack("e*")
        raise "decide: the policy program failed" unless @run.call(@in_table, @out_table).zero?
        @out[0, @n_actions * 4].unpack("e*")
      end

      def act(domain, decision)
        raise ArgumentError, "decide: a model of #{@n_actions} actions given the #{domain.name} domain (#{domain.n_actions})" unless domain.n_actions == @n_actions
        z = logits(decision.vector)
        z.each_index.max_by { |k| [z[k], -k] }
      end
    end

    # A policy from a file: .onnx (run by uop), or the .json of Net#to_json (run in Ruby, for training checkpoints), or a baseline name.
    def self.load_policy(name, baselines = {})
      return baselines.fetch(name) if baselines.key?(name)
      return OnnxPolicy.load(name) if name.end_with?(".onnx")
      Net.from_json(File.read(name))
    end
  end
end
