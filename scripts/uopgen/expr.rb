# frozen_string_literal: true
# Elementwise functions as trees, apart from any chip: [op, args..] over [:in, i], the i-th operand, and [:const, v]. Hexagon's kernels are
# rendered from them (targets/onnx_dsp_ops.rb), its 8-bit maps and the Metis' activations are tables of their values.
module UopGen
  module Expr
    Error = Class.new(StandardError)
    BINARY = { "Add" => :add, "Sub" => :sub, "Mul" => :mul, "Div" => :div, "Max" => :max, "Min" => :min, "Equal" => :eq, "Less" => :lt,
               "LessOrEqual" => :le, "Greater" => :gt, "GreaterOrEqual" => :ge }.freeze

    module_function

    # An elementwise ONNX op as an expression of its operands t; number: a constant input's value
    def from_onnx(node, t, number)
      x = t[0]
      c = ->(v) { [:const, v] }
      clip = ->(e, lo, hi) { e = [:max, e, c.(lo)] if lo; hi ? [:min, e, c.(hi)] : e }
      hard = ->(a, b) { clip.([:add, [:mul, x, c.(a)], c.(b)], 0.0, 1.0) }
      case (op = node.op_type)
      when "Neg" then [:neg, x]
      when "Sigmoid" then [:sigmoid, x]
      when "Where" then [:where, *t]
      when "Relu" then clip.(x, 0.0, nil)
      when "Clip"
        lo, hi = [1, 2].map { |i| node.inputs[i].to_s.empty? ? nil : (number.call(node.inputs[i]) or raise Error, "#{node.name}: a Clip's bound that is not a constant") }
        clip.(x, lo, hi)
      when "HardSigmoid" then hard.(node["alpha"] || 0.2, node["beta"] || 0.5)
      when "HardSwish" then [:mul, x, hard.(1.0 / 6, 0.5)]
      when "LeakyRelu"
        a = node["alpha"] || 0.01
        raise Error, "#{node.name}: LeakyRelu of slope #{a}" if a > 1

        [:max, x, [:mul, x, c.(a)]]
      when "Erf" then [:erf, x]
      when "Exp" then [:exp, x]
      when "Tanh" then [:sub, [:mul, [:sigmoid, [:mul, x, c.(2.0)]], c.(2.0)], c.(1.0)]
      when "Gelu"
        case (how = node["approximate"] || "none")
        when "none" then [:mul, [:mul, x, c.(0.5)], [:add, [:erf, [:mul, x, c.(Math.sqrt(0.5))]], c.(1.0)]]
        when "tanh" # (1 + tanh(y)) / 2 is sigmoid(2 y)
          [:mul, x, [:sigmoid, [:mul, [:mul, x, c.(2 * Math.sqrt(2 / Math::PI))], [:add, [:mul, [:mul, x, x], c.(0.044715)], c.(1.0)]]]]
        else raise Error, "#{node.name}: Gelu approximate #{how}"
        end
      else [BINARY.fetch(op) { raise Error, "#{node.name}: #{op} is not an elementwise op" }, t[0], t[1]]
      end
    end

    # The value for one operand, x
    def value(e, x)
      case e[0]
      when :in then x
      when :const then e[1]
      when :add then value(e[1], x) + value(e[2], x)
      when :sub then value(e[1], x) - value(e[2], x)
      when :mul then value(e[1], x) * value(e[2], x)
      when :div then value(e[1], x) / value(e[2], x)
      when :max then [value(e[1], x), value(e[2], x)].max
      when :min then [value(e[1], x), value(e[2], x)].min
      when :neg then -value(e[1], x)
      when :sigmoid then 1 / (1 + Math.exp(-value(e[1], x)))
      when :exp then Math.exp(value(e[1], x))
      when :erf then Math.erf(value(e[1], x))
      else raise Error, "#{e[0]} of one value"
      end
    end

    # e with its operand replaced
    def of(e, operand) = e[0] == :in ? operand : e.map { |a| a.is_a?(Array) ? of(a, operand) : a }
  end
end
