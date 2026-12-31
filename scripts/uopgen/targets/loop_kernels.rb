# frozen_string_literal: true
# The bodies of the ONNX Loop and Scan that host_image makes a hand-written kernel of: flood fill (Ints.reach) and the edge
# slopes of ffmpeg's estdif (Ints.estdif). Ints writes them with these, and host_image makes them anew from what it reads of a
# body and takes only one that is the same, so a body that means something else is refused.
require_relative "onnx_model"

module UopGen
  module LoopKernels
    OM = OnnxModel
    INT32 = 6
    INT64 = 7
    BOOL = 9
    FLOAT = 1
    BIG = 1 << 30

    module_function

    class Body
      attr_reader :nodes, :inits

      def initialize(name)
        @name, @nodes, @inits, @count = name, [], [], 0
      end

      def init(values, dims, what, dtype = :int32)
        name = "#{@name}_#{what}"
        @inits << OM::Tensor.new(name, dtype == :int32 ? INT32 : INT64, dims, values.pack(dtype == :int32 ? "l<*" : "q<*"), nil)
        name
      end

      def node(op, ins, out = nil, **attrs)
        out ||= "#{@name}_v#{@count += 1}"
        @nodes << OM::Node.new(op, "", "", ins, [out], attrs.sort_by { |k, _| k.to_s }.to_h { |k, v| [k.to_s, v] })
        out
      end

      def value(what, dtype, dims) = OM::Value.new(what, dtype, dims)
      def graph(inputs, outputs) = OM::Graph.new(@name, @nodes, @inits.to_h { |t| [t.name, t] }, inputs, outputs, {})
    end

    # The pixels of `cand` connected to one of `m` (both 0 or 1), through sides (eight: also corners). Body of an ONNX Loop
    # whose state is m: it grows by one pixel, until it stays as it is.
    def reach(name, cand, eight, h, w)
      b = Body.new(name)
      iter, go, m, more, out = %w[iter go m more next].map { |x| "#{name}_#{x}" }
      held = b.node("Min", [m, cand])
      f = b.node("Cast", [held], to: FLOAT)
      grown =
        if eight
          b.node("MaxPool", [f], kernel_shape: [3, 3], pads: [1, 1, 1, 1])
        else
          v = b.node("MaxPool", [f], kernel_shape: [3, 1], pads: [1, 0, 1, 0])
          x = b.node("MaxPool", [f], kernel_shape: [1, 3], pads: [0, 1, 0, 1])
          b.node("Max", [v, x])
        end
      b.node("Min", [b.node("Cast", [grown], to: INT32), cand], out)
      diff = b.node("Abs", [b.node("Sub", [out, m])])
      total = b.node("ReduceSum", [diff], keepdims: 0)
      b.node("Greater", [total, b.init([0], [], "zero")], more)
      shape = [1, 1, h, w]
      b.graph([b.value(iter, INT64, []), b.value(go, BOOL, []), b.value(m, INT32, shape)],
              [b.value(more, BOOL, []), b.value(out, INT32, shape)])
    end

    ESTDIF = %w[rslope redge ecost mcost dcost interp].freeze

    # Body of the ONNX Scan along the columns of vf_estdif.c's interpolate: the state is the edge slope k of each line, which
    # each pixel gets from the one before it. lines: [prev, next, prev2, next2, prev3, next3], images [1, 1, h, w] of int32.
    def estdif(name, lines, h, w, params)
      rslope, redge, ecost, mcost, dcost, interp = params
      b = Body.new(name)
      pv, nx, pv2, nx2, pv3, nx3 = lines
      k, xs, k_out, out = %w[k xs k_out out].map { |x| "#{name}_#{x}" }
      b.init(params, [params.size], "params")
      slopes = (-rslope..rslope).to_a
      n = slopes.size
      m = 2 * redge + 1
      zero = b.init([0], [], "zero")
      last = b.init([w - 1], [], "last")
      one_of = ->(v, what) { b.init(v, [v.size], what) }
      ix = b.node("Reshape", [xs, b.init([1, 1, 1, 1], [4], "one4", :int64)])
      around = b.init(slopes, [1, 1, 1, n], "slopes")
      kz = b.node("Mul", [k, zero])
      a = b.node("Add", [kz, around])
      bb = b.node("Add", [k, around])
      s = b.node("Concat", [a, bb], axis: 3)
      s5 = b.node("Unsqueeze", [s, b.init([4], [1], "axis4", :int64)])
      x5 = b.node("Unsqueeze", [ix, b.node("Identity", ["#{name}_axis4"])])
      j = b.init((-redge..redge).to_a, [1, 1, 1, 1, m], "j")
      flat = b.init([1, 1, h, -1], [4], "flat", :int64)
      there = lambda do |sum|
        clipped = b.node("Clip", [sum, zero, last])
        b.node("Cast", [b.node("Reshape", [clipped, flat])], to: INT64)
      end
      xx = there.(b.node("Add", [b.node("Add", [x5, s5]), j]))
      yy = there.(b.node("Add", [b.node("Sub", [x5, s5]), j]))
      get = ->(line, at) { b.node("GatherElements", [line, at], axis: 3) }
      apart = ->(p, q) { b.node("Abs", [b.node("Sub", [p, q])]) }
      d1 = apart.(get.(pv, xx), get.(nx, yy))
      d2 = apart.(get.(pv2, xx), get.(pv, yy))
      d3 = apart.(get.(nx, xx), get.(nx2, yy))
      sums = b.node("Add", [b.node("Add", [d1, d2]), d3])
      sums = b.node("Reshape", [sums, b.init([1, 1, h, 2 * n, m], [5], "back", :int64)])
      sum = b.node("ReduceSum", [sums, b.init([4], [1], "axis", :int64)], keepdims: 0)
      at = lambda do |v|
        b.node("Cast", [b.node("Clip", [v, zero, last])], to: INT64)
      end
      col = b.node("Add", [b.node("Mul", [s, zero]), ix])
      px = get.(pv, at.(col))
      qx = get.(nx, at.(col))
      mid = b.node("Add", [get.(pv, at.(b.node("Add", [col, s]))), get.(nx, at.(b.node("Sub", [col, s])))])
      mid = b.node("Div", [b.node("Add", [mid, one_of.([1], "one")]), one_of.([2], "two")])
      middle = b.node("Add", [apart.(px, mid), apart.(qx, mid)])
      cost = b.node("Add", [b.node("Mul", [sum, one_of.([ecost], "ecost")]), b.node("Mul", [middle, one_of.([mcost], "mcost")])])
      cost = b.node("Add", [cost, b.node("Mul", [b.node("Abs", [s]), one_of.([dcost], "dcost")])])
      # the first candidates count only while |k| is over the radius
      first = b.node("Equal", [b.init(([1] * n) + ([0] * n), [1, 1, 1, 2 * n], "first"), one_of.([1], "yes")])
      still = b.node("Not", [b.node("Greater", [b.node("Abs", [k]), one_of.([rslope], "radius")])])
      cost = b.node("Where", [b.node("And", [first, still]), one_of.([BIG], "big"), cost])
      best = b.node("ArgMin", [cost], axis: 3, keepdims: 1)
      b.node("GatherElements", [s, best], k_out, axis: 3)
      kx = b.node("Add", [b.node("Mul", [k_out, zero]), ix])
      pair = lambda do |up, down, times|
        step = b.node("Mul", [k_out, one_of.([times], "t#{times}")])
        b.node("Add", [get.(up, at.(b.node("Add", [kx, step]))), get.(down, at.(b.node("Sub", [kx, step])))])
      end
      near = pair.(pv, nx, 1)
      far = pair.(pv2, nx2, 3)
      outer = pair.(pv3, nx3, 5)
      full = one_of.([255], "max")
      made =
        case interp
        when 0 then b.node("Div", [b.node("Add", [near, b.node("Identity", ["#{name}_one"])]), b.node("Identity", ["#{name}_two"])])
        when 1
          v = b.node("Sub", [b.node("Mul", [near, one_of.([9], "nine")]), far])
          v = b.node("Add", [v, one_of.([8], "eight")])
          b.node("Clip", [b.node("Div", [v, one_of.([16], "sixteen")]), zero, full])
        else
          v = b.node("Sub", [b.node("Mul", [near, one_of.([20], "twenty")]), b.node("Mul", [far, one_of.([5], "five")])])
          v = b.node("Add", [b.node("Add", [v, outer]), one_of.([16], "sixteen")])
          b.node("Clip", [b.node("Div", [v, one_of.([32], "thirty")]), zero, full])
        end
      b.node("Squeeze", [made, b.init([3], [1], "axis3", :int64)], out)
      b.graph([b.value(k, INT32, [1, 1, h, 1]), b.value(xs, INT32, [1, 1, 1])],
              [b.value(k_out, INT32, [1, 1, h, 1]), b.value(out, INT32, [1, 1, h])])
    end

    # What a body says, however its tensors are held
    def said(g)
      tensor = lambda do |t|
        data = t.data.is_a?(String) ? t.data.unpack(t.dtype == INT64 ? "q<*" : "l<*") : t.data
        [t.name, t.dtype, t.dims, data]
      end
      [g.nodes.map { |n| [n.op_type, n.domain, n.inputs, n.outputs, n.attrs.map { |k, v| [k.to_s, v] }.sort_by(&:first)] },
       g.initializers.values.map(&tensor), g.inputs.map { |v| [v.name, v.dtype, v.dims] },
       g.outputs.map { |v| [v.name, v.dtype, v.dims] }]
    end
  end
end
