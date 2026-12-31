# frozen_string_literal: true
# A lowered model as native code: render and build of scripts/vision_host.py in Ruby, with host_image.rb in this process.
require "open3"
require "etc"
require_relative "onnx"
require_relative "../targets/host_image"
require_relative "../targets/host_float"

module UopGen
  module Vision
    module Host
      FLAGS = %w[-O3 -march=native -mprefer-vector-width=512 -fopenmp].freeze
      # as vision_host.py says of them
      FLOATS = %w[-ffp-contract=off -fno-math-errno -fno-trapping-math -fno-signed-zeros -ffinite-math-only].freeze
      EXACT = %w[-ffp-contract=off -fno-math-errno -fno-trapping-math].freeze
      GATHERS = "-mtune-ctrl=use_gather_2parts,use_gather_4parts,use_gather_8parts"

      module_function

      # The C program for a Onnx::Model, or Error with what is not supported.
      def render(model)
        backend = model.graph.inputs.any? { |v| v.dtype == Onnx::FLOAT } ? UopGen::HostFloat : UopGen::HostImage
        source = backend.render(UopGen::OnnxModel.parse(Onnx.serialize(model)))
        source + model.meta.select { |k, _| %w[video window].include?(k) }
                      .map { |k, v| "\nconst char image_#{k}[] = \"#{v}\";\n" }.join
      rescue UopGen::HostImage::Error, UopGen::HostFloat::Error, UopGen::OnnxModel::Error => e
        raise Error, "host_image: #{e.message}"
      end

      def gathers(cc)
        return [] unless Etc.uname[:machine] == "x86_64"

        _, err, status = Open3.capture3(cc, GATHERS, "-x", "c", "-", "-S", "-o", File::NULL, stdin_data: "int x;")
        status.success? && err.empty? ? [GATHERS] : []
      end

      # source (C) -> the shared object `out`
      def build(source, out, flags = FLAGS)
        flags = flags.reject { |f| f.start_with?("-mprefer") } unless %w[x86_64 i686].include?(Etc.uname[:machine])
        cc = ENV.fetch("CC", "cc")
        flags += gathers(cc) if flags.include?("-march=native")
        floats = source.start_with?("// float image") ? EXACT : FLOATS
        _, err, status = Open3.capture3(cc, "-std=gnu11", *flags, *floats, "-shared", "-fPIC", "-x", "c", "-", "-o", out,
                                        stdin_data: source)
        raise Error, "#{cc}: #{err[0, 2000]}" unless status.success?
      end
    end
  end
end
