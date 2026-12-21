# Solver-independent symbolic expression AST for Path B proof verification.
module PathbProof
  module SymExpr
    class SVal; end

    SBoolVal = Struct.new(:value)
    SBVVal = Struct.new(:value, :width)
    SFPVal = Struct.new(:value, :width)
    SVar = Struct.new(:name, :kind, :width, :signed) do
      def initialize(name, kind, width = 64, signed = true)
        super
      end
    end
    SUnOp = Struct.new(:op, :operand, :width, :signed) do
      def initialize(op, operand, width = 0, signed = true)
        super
      end
    end
    SBinOp = Struct.new(:op, :lhs, :rhs, :width, :signed) do
      def initialize(op, lhs, rhs, width = 0, signed = true)
        super
      end
    end
    SIte = Struct.new(:cond, :then_v, :else_v)
    SArrayVar = Struct.new(:name, :elem_width) do
      def initialize(name, elem_width = 32)
        super
      end
    end
    SArrayStore = Struct.new(:arr, :idx, :val)
    SArraySelect = Struct.new(:arr, :idx)
    SArrayRangeHavoc = Struct.new(:old_arr, :fresh_arr, :lo, :hi)

    BOOL_BINOPS = %w[and or implies eq ne slt sle sgt sge ult ule ugt uge feq fne flt fle fgt fge].freeze
    BOOL_UNOPS = %w[not to_bool fp_isnan fp_isinf fp_isfinite].freeze
    FP_BINOPS = %w[fadd fsub fmul fdiv].freeze

    def self.s_width(v)
      return v.width if v.is_a?(SBVVal) || v.is_a?(SFPVal) || v.is_a?(SVar)
      return (v.width && v.width != 0 ? v.width : s_width(v.operand)) if v.is_a?(SUnOp)
      if v.is_a?(SBinOp)
        return 1 if BOOL_BINOPS.include?(v.op)

        return v.width && v.width != 0 ? v.width : s_width(v.lhs)
      end
      return s_width(v.then_v) if v.is_a?(SIte)

      64
    end

    def self.s_is_bool(v)
      return true if v.is_a?(SBoolVal)
      return v.kind == "bool" if v.is_a?(SVar)
      return BOOL_UNOPS.include?(v.op) if v.is_a?(SUnOp)
      return BOOL_BINOPS.include?(v.op) if v.is_a?(SBinOp)
      return s_is_bool(v.then_v) if v.is_a?(SIte)

      false
    end

    def self.s_is_fp(v)
      return true if v.is_a?(SFPVal)
      return v.kind == "fp" if v.is_a?(SVar)
      return v.op == "fp_neg" if v.is_a?(SUnOp)
      return FP_BINOPS.include?(v.op) if v.is_a?(SBinOp)
      return s_is_fp(v.then_v) if v.is_a?(SIte)

      false
    end

    def self.s_not(v)
      return SBoolVal.new(!v.value) if v.is_a?(SBoolVal)
      return v.operand if v.is_a?(SUnOp) && v.op == "not"

      SUnOp.new("not", v, 1)
    end

    def self.s_and(*args)
      flat = []
      args.each do |a|
        if a.is_a?(SBoolVal)
          return SBoolVal.new(false) unless a.value

          next
        end
        flat << a
      end
      return SBoolVal.new(true) if flat.empty?

      res = flat[0]
      flat[1..].each { |x| res = SBinOp.new("and", res, x, 1) }
      res
    end

    def self.s_or(*args)
      flat = []
      args.each do |a|
        if a.is_a?(SBoolVal)
          return SBoolVal.new(true) if a.value

          next
        end
        flat << a
      end
      return SBoolVal.new(false) if flat.empty?

      res = flat[0]
      flat[1..].each { |x| res = SBinOp.new("or", res, x, 1) }
      res
    end

    def self.s_implies(a, b)
      return (a.value ? b : SBoolVal.new(true)) if a.is_a?(SBoolVal)

      SBinOp.new("implies", a, b, 1)
    end

    def self.s_sext(v, width)
      cur = s_width(v)
      return v if cur == width
      if v.is_a?(SBVVal)
        mask = (1 << cur) - 1
        val = v.value & mask
        val -= (1 << cur) if (val & (1 << (cur - 1))) != 0
        return SBVVal.new(val, width)
      end
      return SUnOp.new("trunc", v, width) if cur > width

      SUnOp.new("sext", v, width)
    end

    def self.s_zext(v, width)
      cur = s_width(v)
      return v if cur == width
      return SBVVal.new(v.value & ((1 << cur) - 1), width) if v.is_a?(SBVVal)
      return SUnOp.new("trunc", v, width) if cur > width

      SUnOp.new("zext", v, width)
    end

    def self.s_trunc(v, width)
      return v if s_width(v) == width
      return SBVVal.new(v.value & ((1 << width) - 1), width) if v.is_a?(SBVVal)

      SUnOp.new("trunc", v, width)
    end
  end
end
