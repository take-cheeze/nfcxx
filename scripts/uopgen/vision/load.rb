# frozen_string_literal: true
# A compiled model that is called from Ruby: `load` of scripts/vision_host.py, through Fiddle. Images are memory (Fiddle
# pointers); Host::Kernel#run takes and fills Strings of their bytes, #call_at runs on pointers without copies.
# The command line of vision_host.py:  load.rb MODEL.onnx -o kernel.c|kernel.so
require "fiddle"
require "tmpdir"
require "etc"
require_relative "host"

module UopGen
  module Vision
    module Host
      FREE = Fiddle::Function.new(Fiddle::RUBY_FREE, [Fiddle::TYPE_VOIDP], Fiddle::TYPE_VOID)

      def self.memory(n)
        p = Fiddle::Pointer.malloc([n, 1].max, FREE)
        p[0, [n, 1].max] = "\0".b * [n, 1].max
        p
      end

      class Kernel
        # sizes of the images, [h, w] or [h, w, c]; float: float32 pixels
        attr_reader :inputs, :outputs, :float, :source

        def initialize(model, threads = nil, flags = FLAGS)
          @source = Host.render(model)
          @inputs, @outputs, @float = Kernel.sizes(model)
          Dir.mktmpdir do |dir|
            so = File.join(dir, "kernel.so")
            Host.build(@source, so, flags)
            @lib = Fiddle.dlopen(so)
          end
          @new = Fiddle::Function.new(@lib["image_new"], [Fiddle::TYPE_INT], Fiddle::TYPE_VOIDP)
          @free = Fiddle::Function.new(@lib["image_free"], [Fiddle::TYPE_VOIDP], Fiddle::TYPE_VOID)
          @run = Fiddle::Function.new(@lib["image_run"], [Fiddle::TYPE_VOIDP] * 3, Fiddle::TYPE_VOID)
          plan(threads || Etc.nprocessors)
        end

        def self.sizes(model)
          turned = ->(n, perm) { n.op_type == "Transpose" && n.attrs["perm"] == perm }
          nodes = model.graph.nodes
          # one row of colours, [1, 1, W, C], has the shape of a plane of C columns: the nodes about it say which it is
          colours = nodes.select { |n| turned.(n, [0, 3, 1, 2]) }.map { |n| n.inputs[0] } +
                    nodes.select { |n| turned.(n, [0, 2, 3, 1]) }.map { |n| n.outputs[0] }
          size = ->(v) { v.dims[1] == 1 && !(colours.include?(v.name) && [3, 4].include?(v.dims[3])) ? v.dims[2..] : v.dims[1..] }
          fed = model.graph.inputs.reject { |v| model.graph.initializers.key?(v.name) }
          [fed.map(&size), model.graph.outputs.map(&size), model.graph.inputs.any? { |v| v.dtype == Onnx::FLOAT }]
        end

        # bytes of an image of this size
        def bytes(size) = size.inject(:*) * (float ? 4 : 1)

        # The same code with memory of its own, to run at the same time as this one.
        def twin(threads = 1)
          dup.tap { |t| t.send(:plan, threads) }
        end

        # inputs, outputs: pointers (or addresses), one for each image
        def call_at(ins, outs)
          @run.call(@plan, pointers(@in, ins), pointers(@out, outs))
        end

        # Strings of the images' bytes -> those of the results.
        def run(*images)
          unless images.size == inputs.size && images.zip(inputs).all? { |s, size| s.bytesize == bytes(size) }
            raise Error, "the model takes images of the sizes #{inputs}"
          end

          ins = images.map { |s| Host.memory(s.bytesize).tap { |p| p[0, s.bytesize] = s } }
          outs = outputs.map { |size| Host.memory(bytes(size)) }
          call_at(ins, outs)
          outs.zip(outputs).map { |p, size| p[0, bytes(size)] }
        end

        private

        def plan(threads)
          got = @new.call(threads)
          raise Error, "image_new" if got.null?

          @plan = Fiddle::Pointer.new(got.to_i, 0, @free)
          @in = Host.memory(inputs.size * Fiddle::SIZEOF_VOIDP)
          @out = Host.memory(outputs.size * Fiddle::SIZEOF_VOIDP)
        end

        def pointers(table, at)
          table[0, at.size * Fiddle::SIZEOF_VOIDP] = at.map(&:to_i).pack("J*")
          table
        end
      end

      def self.load(model, threads = nil, flags = FLAGS) = Kernel.new(model, threads, flags)
    end
  end
end

if $PROGRAM_NAME == __FILE__
  require_relative "define"
  abort "usage: load.rb MODEL.onnx -o kernel.c|kernel.so" unless ARGV.size == 3 && ARGV[1] == "-o"
  begin
    v = UopGen::Vision
    source = v::Host.render(v::Define.parsed(File.binread(ARGV[0])))
    ARGV[2].end_with?(".so") ? v::Host.build(source, ARGV[2]) : File.write(ARGV[2], source)
  rescue UopGen::Vision::Error, UopGen::OnnxModel::Error, Errno::ENOENT => e
    abort "vision_host: #{e.message}"
  end
end
