# frozen_string_literal: true
# An ONNX file read by uop's importer (lib/uop's hir::Graph, through scripts/uopgen/onnx2hir.cpp) as an OnnxModel::Graph, so that a
# generator takes the same models with the same shapes and dtypes as the rest of uop.
require "json"
require "open3"
require_relative "onnx_model"

module UopGen
  module OnnxHir
    OM = OnnxModel
    ROOT = File.expand_path("../../..", __dir__)

    # -> [the graph, nil], or [nil, why not]: the importer does not take the model, or there is no compiler to build it with
    def self.load(path, tool = File.join(ROOT, "build/onnx2hir"))
      out, err, status = Open3.capture3(File.join(ROOT, "scripts/uopgen/build_tool.sh"), "onnx2hir", tool)
      return [nil, "onnx2hir did not build: #{(err.lines.grep(/error/i).first || err.lines.last || out).to_s.strip}"] unless status.success?

      out, err, status = Open3.capture3(tool, path)
      return [nil, err.strip] unless status.success?

      [graph(JSON.parse(out, allow_nan: true)), nil]
    end

    def self.graph(json)
      value = ->(v) { OM::Value.new(v["name"], v["dtype"], v["dims"]) }
      nodes = json["nodes"].map do |n|
        attrs = n["attrs"].transform_values { |a| a.is_a?(Hash) ? tensor(a) : a }
        OM::Node.new(n["op"], n["domain"], n["name"], n["inputs"], n["outputs"], attrs)
      end
      initializers = json["initializers"].to_h { |t| [t["name"], tensor(t)] }
      OM::Graph.new("", nodes, initializers, json["inputs"].map(&value), json["outputs"].map(&value), [])
    end

    def self.tensor(t) = OM::Tensor.new(t["name"].to_s, t["dtype"], t["dims"], [t["data"]].pack("H*"), nil)
  end
end
