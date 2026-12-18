# The decision domain of a Hexagon loop nest's schedule (decide.rb, docs/notes/uop-decide.md): for a kernel that can run in HVX vectors,
# which of the options the renderer takes globally (--tile, --prefetch, --overlap=dma, --no-vector) does this kernel get? The
# renderer's own answer is `--auto` (the copies for a reduction, l2fetch for the rest); a policy answers per kernel from the kernel's shape.
require_relative "decide"

module UopGen
  module HexSchedule
    ACTIONS = %w[plain tile2 prefetch dma scalar].freeze
    SCHEDULE = Decide::Domain.new("hexagon-schedule", ACTIONS,
                                  %w[reduction elements lanes outer_iterations reduce_extent vector_loads bytes_per_iteration tileable])

    # What the renderer knows of a kernel at the decision: `loads` are the vector loads of its body.
    Decision = Struct.new(:reduce, :numel, :lanes, :outer, :rlen, :loads, :tileable) do
      def vector
        [reduce ? 1.0 : 0.0, Math.log2(1 + numel) / 20.0, Math.log2(lanes) / 10.0, Math.log2(1 + outer) / 16.0, Math.log2(1 + rlen) / 12.0,
         loads / 8.0, Math.log2(1 + lanes * 4 * loads) / 20.0, tileable ? 1.0 : 0.0]
      end
    end

    # The renderer's settings of an action: tile (1 or 2), vector, l2fetch, copies.
    def self.settings(action, d)
      case ACTIONS.fetch(action)
      when "tile2" then { tile: d.tileable ? 2 : 1, vector: true, prefetch: false, dma: false }
      when "prefetch" then { tile: 1, vector: true, prefetch: true, dma: false }
      when "dma" then { tile: 1, vector: true, prefetch: false, dma: true }
      when "scalar" then { tile: 1, vector: false, prefetch: false, dma: false }
      else { tile: 1, vector: true, prefetch: false, dma: false }
      end
    end

    PLAIN = Decide::Fixed.new(0)
    # --auto's rule: the copies for a reduction, l2fetch for the rest
    AUTO = Decide::Fn.new { |_, d| d.reduce ? 3 : 2 }
    TILE = Decide::Fn.new { |_, d| d.tileable ? 1 : 0 }

    def self.baselines
      [["plain", PLAIN], ["tile2", TILE], ["prefetch", Decide::Fixed.new(2)], ["dma", Decide::Fixed.new(3)], ["scalar", Decide::Fixed.new(4)],
       ["auto", AUTO], ["reduction:tile2 else prefetch", Decide::Fn.new { |_, d| d.reduce && d.tileable ? 1 : 2 }]]
    end

    # plain, tile2, prefetch, dma, scalar, auto (--auto's rule), or a trained policy: an .onnx model run by the UOp infrastructure, or Net's .json
    def self.load_policy(name)
      b = baselines.to_h { |n, pol| [n, pol] }
      return b[name] if b.key?(name)
      require_relative "decide_onnx"
      Decide.load_policy(name)
    end
  end
end
