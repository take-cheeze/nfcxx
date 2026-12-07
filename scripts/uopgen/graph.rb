# The UOp graph as nfcuop::graph_json writes it (lib/uop/nfcuop_cgen.hpp), as Ruby objects.
#
# Every node appears once, sources first. A Const's value is exact: an Integer, or a Float parsed from C's %a text (Kernel#Float reads
# hexadecimal floats).
require "json"

module UopGen
  DTYPES = %w[bool int8 int32 int64 float32 float64].freeze
  MOVEMENT = %w[RESHAPE PERMUTE EXPAND SHRINK PAD FLIP].freeze
  REDUCE = %w[REDUCE_SUM REDUCE_MAX].freeze

  # A node; nodes are compared by identity (a plain object's hash and eql?).
  class Node
    attr_accessor :index, :op, :dtype, :shape, :arg, :src, :name, :value

    def initialize(index, op, dtype, shape, arg, src, name = nil, value = nil)
      @index, @op, @dtype, @shape, @arg, @src, @name, @value = index, op, dtype, shape, arg, src, name, value
    end

    def inspect = "Node(#{index} #{op} #{dtype} #{shape})"
  end

  def self.numel(shape) = shape.reduce(1, :*)

  def self.parse_value(dtype, text)
    return Integer(text, 10) unless %w[float32 float64].include?(dtype)
    case text
    when "inf" then Float::INFINITY
    when "-inf" then -Float::INFINITY
    when "nan" then Float::NAN
    else Float(text)
    end
  end

  Graph = Struct.new(:nodes, :roots, :inputs) do
    def self.load(io)
      doc = JSON.parse(io.read)
      raise ArgumentError, "uopgen: graph version #{doc["version"].inspect}, expected 1" unless doc["version"] == 1
      nodes = []
      doc["nodes"].each_with_index do |d, k|
        raise ArgumentError, "uopgen: unknown dtype #{d["dtype"]}" unless DTYPES.include?(d["dtype"])
        n = Node.new(k, d["op"], d["dtype"], d["shape"].dup, d["arg"].dup, d["src"].map { |s| nodes[s] }, d["name"])
        n.value = UopGen.parse_value(n.dtype, d["value"]) if n.op == "CONST"
        nodes << n
      end
      new(nodes, doc["roots"].map { |r| nodes[r] }, doc["inputs"].dup)
    end
  end
end
