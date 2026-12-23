# Self-hosted pure-Ruby SMT-lite theorem prover for Path B proof verification.
# Requires NO external Lean, Lake, or Z3 runtime.
#
# Fragments supported:
#   - Abstract IEEE-754 float NaN/Inf/Zero model (Tseitin + DPLL SAT)
#   - Linear integer arithmetic with arbitrary-precision integers, arrays,
#     constant division/remainder, and triangular sum lemmas (equality elim +
#     interval propagation + Fourier-Motzkin with witness reconstruction)
#   - Fixed-width bit-vectors with bitwise/shift/arithmetic ops (bit-blasting + DPLL SAT)
require_relative "sym_expr"
require_relative "types"

module PathbProof
  module SelfProver
    include SymExpr

    # ── Minimal DPLL SAT solver (1-based integer literals) ──
    class SatSolver
      attr_reader :num_vars

      def initialize
        @num_vars = 0
        @clauses = []
      end

      def new_var
        @num_vars += 1
        @num_vars
      end

      def add_clause(*lits)
        c = lits.flatten.uniq
        # Tautology check
        c.each { |l| return if c.include?(-l) }
        @clauses << c
      end

      def add_true(lit)
        add_clause(lit)
      end

      def add_false(lit)
        add_clause(-lit)
      end

      def add_and(a, b)
        out = new_var
        add_clause(-out, a)
        add_clause(-out, b)
        add_clause(out, -a, -b)
        out
      end

      def add_or(a, b)
        out = new_var
        add_clause(out, -a)
        add_clause(out, -b)
        add_clause(-out, a, b)
        out
      end

      def add_xor(a, b)
        out = new_var
        add_clause(-out, -a, -b)
        add_clause(-out, a, b)
        add_clause(out, -a, b)
        add_clause(out, a, -b)
        out
      end

      def add_iff(a, b)
        out = new_var
        add_clause(-out, -a, b)
        add_clause(-out, a, -b)
        add_clause(out, -a, -b)
        add_clause(out, a, b)
        out
      end

      def add_ite(c, t, e)
        out = new_var
        add_clause(-c, -t, out)
        add_clause(-c, t, -out)
        add_clause(c, -e, out)
        add_clause(c, e, -out)
        out
      end

      def const_true
        @const_true ||= begin
          v = new_var
          add_clause(v)
          v
        end
      end

      def const_false
        -const_true
      end

      def solve(max_steps: 50_000)
        return [:unsat, nil] if @clauses.any?(&:empty?)

        # Build occurrence lists for fast queue-based unit propagation (BCP).
        occ = Array.new(@num_vars + 1) { [] }
        @clauses.each_with_index do |c, ci|
          c.each { |lit| occ[lit.abs] << ci }
        end

        assign = Array.new(@num_vars + 1, nil)
        # Seed unit clauses
        queue = []
        @clauses.each do |c|
          if c.length == 1
            lit = c[0]
            v = lit.abs
            val = lit > 0
            if assign[v].nil?
              assign[v] = val
              queue << v
            elsif assign[v] != val
              return [:unsat, nil]
            end
          end
        end

        steps = [0]
        res = dpll(occ, assign, queue, max_steps, steps)
        return [:unknown, nil] if res == :limit
        return [:unsat, nil] if res.nil?

        [:sat, res]
      end

      private

      def propagate(occ, assign, queue)
        qi = 0
        while qi < queue.length
          v = queue[qi]
          qi += 1
          occ[v].each do |ci|
            c = @clauses[ci]
            unassigned = 0
            un_count = 0
            sat = false
            c.each do |lit|
              val = assign[lit.abs]
              if val.nil?
                unassigned = lit
                un_count += 1
                break if un_count > 1
              elsif (lit > 0 && val) || (lit < 0 && !val)
                sat = true
                break
              end
            end
            next if sat
            return false if un_count == 0

            if un_count == 1
              uv = unassigned.abs
              assign[uv] = unassigned > 0
              queue << uv
            end
          end
        end
        true
      end

      def dpll(occ, assign, queue, max_steps, steps)
        steps[0] += 1
        return :limit if steps[0] > max_steps

        local = assign.dup
        return nil unless propagate(occ, local, queue)

        # Find shortest unsatisfied clause to branch on (prefer binary clauses).
        best_clause = nil
        best_len = 1_000_000
        @clauses.each do |c|
          sat = false
          un = 0
          c.each do |lit|
            v = local[lit.abs]
            if v.nil?
              un += 1
            elsif (lit > 0 && v) || (lit < 0 && !v)
              sat = true
              break
            end
          end
          next if sat
          return nil if un == 0

          if un < best_len
            best_len = un
            best_clause = c
            break if un == 2
          end
        end

        return local if best_clause.nil?

        pick = best_clause.find { |lit| local[lit.abs].nil? }
        var = pick.abs
        # Try false then true (finds small integer counterexamples quickly).
        [false, true].each do |val|
          nxt = local.dup
          nxt[var] = val
          res = dpll(occ, nxt, [var], max_steps, steps)
          return res if res == :limit
          return res unless res.nil?
        end
        nil
      end
    end

    # ── Shared AST helpers ──
    def self.collect_vars(expr, out, arrays)
      if expr.is_a?(SymExpr::SVar)
        out[expr.name] = expr
      elsif expr.is_a?(SymExpr::SArrayVar)
        arrays[expr.name] = expr
      elsif expr.is_a?(SymExpr::SUnOp)
        collect_vars(expr.operand, out, arrays)
      elsif expr.is_a?(SymExpr::SBinOp)
        collect_vars(expr.lhs, out, arrays)
        collect_vars(expr.rhs, out, arrays)
      elsif expr.is_a?(SymExpr::SIte)
        collect_vars(expr.cond, out, arrays)
        collect_vars(expr.then_v, out, arrays)
        collect_vars(expr.else_v, out, arrays)
      elsif expr.is_a?(SymExpr::SArrayStore)
        collect_vars(expr.arr, out, arrays)
        collect_vars(expr.idx, out, arrays)
        collect_vars(expr.val, out, arrays)
      elsif expr.is_a?(SymExpr::SArraySelect)
        collect_vars(expr.arr, out, arrays)
        collect_vars(expr.idx, out, arrays)
      elsif expr.is_a?(SymExpr::SArrayRangeHavoc)
        collect_vars(expr.old_arr, out, arrays)
        collect_vars(expr.fresh_arr, out, arrays)
        collect_vars(expr.lo, out, arrays)
        collect_vars(expr.hi, out, arrays)
      end
    end

    def self.has_fp?(expr)
      return true if expr.is_a?(SymExpr::SFPVal) || (expr.is_a?(SymExpr::SVar) && expr.kind == "fp")
      return expr.op.start_with?("fp_") || has_fp?(expr.operand) if expr.is_a?(SymExpr::SUnOp)
      if expr.is_a?(SymExpr::SBinOp)
        return true if %w[fadd fsub fmul fdiv feq fne flt fle fgt fge].include?(expr.op)

        return has_fp?(expr.lhs) || has_fp?(expr.rhs)
      end
      return has_fp?(expr.cond) || has_fp?(expr.then_v) || has_fp?(expr.else_v) if expr.is_a?(SymExpr::SIte)

      false
    end

    def self.has_bitop?(expr)
      if expr.is_a?(SymExpr::SBinOp)
        return true if %w[shl ashr lshr band bor bxor].include?(expr.op)

        return has_bitop?(expr.lhs) || has_bitop?(expr.rhs)
      end
      if expr.is_a?(SymExpr::SUnOp)
        return true if expr.op == "bnot"

        return has_bitop?(expr.operand)
      end
      return has_bitop?(expr.cond) || has_bitop?(expr.then_v) || has_bitop?(expr.else_v) if expr.is_a?(SymExpr::SIte)

      false
    end

    def self.has_array_or_div?(expr)
      return true if expr.is_a?(SymExpr::SArrayVar) || expr.is_a?(SymExpr::SArrayStore) ||
                     expr.is_a?(SymExpr::SArraySelect) || expr.is_a?(SymExpr::SArrayRangeHavoc)
      return true if expr.is_a?(SymExpr::SUnOp) && %w[sext zext].include?(expr.op) && expr.width == 128
      if expr.is_a?(SymExpr::SBinOp)
        return true if %w[sdiv srem udiv urem].include?(expr.op)
        return true if expr.op == "mul" && !(expr.lhs.is_a?(SymExpr::SBVVal) || expr.rhs.is_a?(SymExpr::SBVVal))

        return has_array_or_div?(expr.lhs) || has_array_or_div?(expr.rhs)
      end
      return has_array_or_div?(expr.operand) if expr.is_a?(SymExpr::SUnOp)
      return has_array_or_div?(expr.cond) || has_array_or_div?(expr.then_v) || has_array_or_div?(expr.else_v) if expr.is_a?(SymExpr::SIte)

      false
    end

    # ── Abstract IEEE-754 Float NaN/Inf/Zero Solver ──
    def self.fp_triple_sat(expr, var_map, sat)
      if expr.is_a?(SymExpr::SFPVal)
        n = expr.value.nan? ? sat.const_true : sat.const_false
        i = expr.value.infinite? ? sat.const_true : sat.const_false
        z = expr.value == 0.0 ? sat.const_true : sat.const_false
        return [n, i, z]
      end
      if expr.is_a?(SymExpr::SVar)
        return var_map[expr.name]
      end
      if expr.is_a?(SymExpr::SUnOp) && expr.op == "fp_neg"
        return fp_triple_sat(expr.operand, var_map, sat)
      end
      if expr.is_a?(SymExpr::SBinOp) && %w[fadd fsub fmul fdiv].include?(expr.op)
        ln, li, lz = fp_triple_sat(expr.lhs, var_map, sat)
        rn, ri, rz = fp_triple_sat(expr.rhs, var_map, sat)
        case expr.op
        when "fadd", "fsub"
          nan = sat.add_or(sat.add_or(ln, rn), sat.add_and(li, ri))
          inf = sat.add_and(-nan, sat.add_or(li, ri))
          return [nan, inf, sat.const_false]
        when "fmul"
          nan = sat.add_or(
            sat.add_or(ln, rn),
            sat.add_or(sat.add_and(li, rz), sat.add_and(lz, ri))
          )
          inf = sat.add_and(-nan, sat.add_or(li, ri))
          zero = sat.add_and(-nan, sat.add_or(lz, rz))
          return [nan, inf, zero]
        when "fdiv"
          nan = sat.add_or(
            sat.add_or(ln, rn),
            sat.add_or(sat.add_and(lz, rz), sat.add_and(li, ri))
          )
          inf = sat.add_and(-nan, sat.add_or(li, rz))
          zero = sat.add_and(-nan, sat.add_or(lz, ri))
          return [nan, inf, zero]
        end
      end
      [sat.const_true, sat.const_true, sat.const_true]
    end

    def self.fp_cond_sat(expr, var_map, sat)
      return (expr.value ? sat.const_true : sat.const_false) if expr.is_a?(SymExpr::SBoolVal)
      if expr.is_a?(SymExpr::SVar)
        return var_map[expr.name]
      end
      if expr.is_a?(SymExpr::SUnOp)
        case expr.op
        when "not" then return -fp_cond_sat(expr.operand, var_map, sat)
        when "fp_isnan" then return fp_triple_sat(expr.operand, var_map, sat)[0]
        when "fp_isinf" then return fp_triple_sat(expr.operand, var_map, sat)[1]
        when "fp_isfinite"
          n, i, _ = fp_triple_sat(expr.operand, var_map, sat)
          return sat.add_and(-n, -i)
        end
      end
      if expr.is_a?(SymExpr::SBinOp)
        case expr.op
        when "and" then return sat.add_and(fp_cond_sat(expr.lhs, var_map, sat), fp_cond_sat(expr.rhs, var_map, sat))
        when "or" then return sat.add_or(fp_cond_sat(expr.lhs, var_map, sat), fp_cond_sat(expr.rhs, var_map, sat))
        when "implies" then return sat.add_or(-fp_cond_sat(expr.lhs, var_map, sat), fp_cond_sat(expr.rhs, var_map, sat))
        when "feq", "fne"
          if expr.rhs.is_a?(SymExpr::SFPVal) && expr.rhs.value == 0.0
            _, _, lz = fp_triple_sat(expr.lhs, var_map, sat)
            return expr.op == "fne" ? -lz : lz
          end
          return sat.const_true
        end
      end
      sat.const_true
    end

    def self.solve_fp(path_cond, condition, raw_vars)
      sat = SatSolver.new
      var_map = {}
      raw_vars.keys.sort.each do |vname|
        sv = raw_vars[vname]
        if sv.kind == "fp"
          var_map[vname] = [sat.new_var, sat.new_var, sat.new_var]
        else
          var_map[vname] = sat.new_var
        end
      end
      path_cond.each { |pc| sat.add_true(fp_cond_sat(pc, var_map, sat)) }
      sat.add_false(fp_cond_sat(condition, var_map, sat))
      status, model = sat.solve
      return ["proved", {}] if status == :unsat
      return ["unknown", {}] if status == :unknown

      ce = {}
      raw_vars.keys.sort.each do |vname|
        sv = raw_vars[vname]
        if sv.kind == "fp"
          nv, iv, zv = var_map[vname]
          ce[vname] = if model[nv]
                        "NaN"
                      elsif model[iv]
                        "Inf"
                      elsif model[zv]
                        "0.0"
                      else
                        "finite"
                      end
        else
          ce[vname] = model[var_map[vname]] ? "true" : "false"
        end
      end
      ["refuted", ce]
    end

    # ── Bit-blasted Bit-Vector Solver ──
    def self.bv_const(val, w, sat)
      masked = val & ((1 << w) - 1)
      Array.new(w) { |i| ((masked >> i) & 1) == 1 ? sat.const_true : sat.const_false }
    end

    def self.bv_extend(bits, target_w, signed, sat)
      return bits[0, target_w] if bits.length >= target_w

      pad = signed ? bits[-1] : sat.const_false
      bits + Array.new(target_w - bits.length, pad)
    end

    def self.bv_add(a, b, sat)
      carry = sat.const_false
      Array.new(a.length) do |i|
        axb = sat.add_xor(a[i], b[i])
        sum = sat.add_xor(axb, carry)
        carry = sat.add_or(sat.add_and(a[i], b[i]), sat.add_and(axb, carry))
        sum
      end
    end

    def self.bv_not(a)
      a.map { |bit| -bit }
    end

    def self.bv_neg(a, sat)
      bv_add(bv_not(a), bv_const(1, a.length, sat), sat)
    end

    def self.bv_sub(a, b, sat)
      carry = sat.const_true
      nb = bv_not(b)
      Array.new(a.length) do |i|
        axb = sat.add_xor(a[i], nb[i])
        sum = sat.add_xor(axb, carry)
        carry = sat.add_or(sat.add_and(a[i], nb[i]), sat.add_and(axb, carry))
        sum
      end
    end

    def self.bv_eq(a, b, sat)
      eq = sat.const_true
      a.length.times do |i|
        eq = sat.add_and(eq, sat.add_iff(a[i], b[i]))
      end
      eq
    end

    def self.bv_ult(a, b, sat)
      # Unsigned less-than via borrow bit of a - b
      carry = sat.const_true
      nb = bv_not(b)
      a.length.times do |i|
        axb = sat.add_xor(a[i], nb[i])
        carry = sat.add_or(sat.add_and(a[i], nb[i]), sat.add_and(axb, carry))
      end
      -carry
    end

    def self.bv_slt(a, b, sat)
      # Flip sign bits and compare unsigned
      fa = a.dup
      fb = b.dup
      fa[-1] = -fa[-1]
      fb[-1] = -fb[-1]
      bv_ult(fa, fb, sat)
    end

    def self.bv_ite(c, t, e, sat)
      Array.new(t.length) { |i| sat.add_ite(c, t[i], e[i]) }
    end

    def self.bv_shl(a, b, sat)
      w = a.length
      cur = a
      max_k = Math.log2(w).ceil
      max_k.times do |k|
        sh = 1 << k
        shifted = Array.new(w) { |i| i >= sh ? cur[i - sh] : sat.const_false }
        cur = bv_ite(b[k], shifted, cur, sat)
      end
      # If any high bit of b (>= max_k) is set, result is 0
      if max_k < w
        ov = sat.const_false
        (max_k...w).each { |k| ov = sat.add_or(ov, b[k]) }
        cur = bv_ite(ov, bv_const(0, w, sat), cur, sat)
      end
      cur
    end

    def self.bv_lshr(a, b, sat)
      w = a.length
      cur = a
      max_k = Math.log2(w).ceil
      max_k.times do |k|
        sh = 1 << k
        shifted = Array.new(w) { |i| i + sh < w ? cur[i + sh] : sat.const_false }
        cur = bv_ite(b[k], shifted, cur, sat)
      end
      if max_k < w
        ov = sat.const_false
        (max_k...w).each { |k| ov = sat.add_or(ov, b[k]) }
        cur = bv_ite(ov, bv_const(0, w, sat), cur, sat)
      end
      cur
    end

    def self.bv_ashr(a, b, sat)
      w = a.length
      sign = a[-1]
      cur = a
      max_k = Math.log2(w).ceil
      max_k.times do |k|
        sh = 1 << k
        shifted = Array.new(w) { |i| i + sh < w ? cur[i + sh] : sign }
        cur = bv_ite(b[k], shifted, cur, sat)
      end
      if max_k < w
        ov = sat.const_false
        (max_k...w).each { |k| ov = sat.add_or(ov, b[k]) }
        cur = bv_ite(ov, Array.new(w, sign), cur, sat)
      end
      cur
    end

    def self.bv_mul_const(a, c, sat)
      w = a.length
      masked = c & ((1 << w) - 1)
      return bv_const(0, w, sat) if masked == 0

      acc = bv_const(0, w, sat)
      w.times do |i|
        next unless ((masked >> i) & 1) == 1

        shifted = Array.new(w) { |j| j >= i ? a[j - i] : sat.const_false }
        acc = bv_add(acc, shifted, sat)
      end
      acc
    end

    def self.to_bv_sat(expr, var_map, w, sat)
      return (expr.value ? sat.const_true : sat.const_false) if expr.is_a?(SymExpr::SBoolVal)
      return bv_const(expr.value, w, sat) if expr.is_a?(SymExpr::SBVVal)

      if expr.is_a?(SymExpr::SVar)
        return var_map[expr.name] if expr.kind == "bool"

        return bv_extend(var_map[expr.name], w, expr.signed, sat)
      end

      if expr.is_a?(SymExpr::SUnOp)
        case expr.op
        when "not"
          return -to_bv_sat(expr.operand, var_map, 1, sat)
        when "to_bool"
          ow = [64, SymExpr.s_width(expr.operand)].max
          op = to_bv_sat(expr.operand, var_map, ow, sat)
          return -bv_eq(op, bv_const(0, ow, sat), sat)
        when "neg"
          return bv_neg(to_bv_sat(expr.operand, var_map, w, sat), sat)
        when "bnot"
          return bv_not(to_bv_sat(expr.operand, var_map, w, sat))
        when "sext", "zext", "trunc"
          return to_bv_sat(expr.operand, var_map, w, sat)
        end
      end

      if expr.is_a?(SymExpr::SBinOp)
        case expr.op
        when "and"
          return sat.add_and(to_bv_sat(expr.lhs, var_map, 1, sat), to_bv_sat(expr.rhs, var_map, 1, sat))
        when "or"
          return sat.add_or(to_bv_sat(expr.lhs, var_map, 1, sat), to_bv_sat(expr.rhs, var_map, 1, sat))
        when "implies"
          return sat.add_or(-to_bv_sat(expr.lhs, var_map, 1, sat), to_bv_sat(expr.rhs, var_map, 1, sat))
        when "eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
          if SymExpr.s_is_bool(expr.lhs) && SymExpr.s_is_bool(expr.rhs)
            l = to_bv_sat(expr.lhs, var_map, 1, sat)
            r = to_bv_sat(expr.rhs, var_map, 1, sat)
            eq = sat.add_iff(l, r)
            return expr.op == "eq" ? eq : -eq
          end
          cw = [64, [SymExpr.s_width(expr.lhs), SymExpr.s_width(expr.rhs)].max].min
          l = to_bv_sat(expr.lhs, var_map, cw, sat)
          r = to_bv_sat(expr.rhs, var_map, cw, sat)
          zext_pair = (expr.lhs.is_a?(SymExpr::SUnOp) && expr.lhs.op == "zext") ||
                      (expr.rhs.is_a?(SymExpr::SUnOp) && expr.rhs.op == "zext")
          case expr.op
          when "eq" then return bv_eq(l, r, sat)
          when "ne" then return -bv_eq(l, r, sat)
          when "slt" then return zext_pair ? bv_ult(l, r, sat) : bv_slt(l, r, sat)
          when "sle" then return zext_pair ? -bv_ult(r, l, sat) : -bv_slt(r, l, sat)
          when "sgt" then return zext_pair ? bv_ult(r, l, sat) : bv_slt(r, l, sat)
          when "sge" then return zext_pair ? -bv_ult(l, r, sat) : -bv_slt(l, r, sat)
          when "ult" then return bv_ult(l, r, sat)
          when "ule" then return -bv_ult(r, l, sat)
          when "ugt" then return bv_ult(r, l, sat)
          when "uge" then return -bv_ult(l, r, sat)
          end
        end

        l = to_bv_sat(expr.lhs, var_map, w, sat)
        r = to_bv_sat(expr.rhs, var_map, w, sat)
        case expr.op
        when "add" then return bv_add(l, r, sat)
        when "sub" then return bv_sub(l, r, sat)
        when "band" then return Array.new(w) { |i| sat.add_and(l[i], r[i]) }
        when "bor" then return Array.new(w) { |i| sat.add_or(l[i], r[i]) }
        when "bxor" then return Array.new(w) { |i| sat.add_xor(l[i], r[i]) }
        when "shl" then return bv_shl(l, r, sat)
        when "lshr" then return bv_lshr(l, r, sat)
        when "ashr" then return bv_ashr(l, r, sat)
        when "mul"
          return bv_mul_const(l, expr.rhs.value, sat) if expr.rhs.is_a?(SymExpr::SBVVal)
          return bv_mul_const(r, expr.lhs.value, sat) if expr.lhs.is_a?(SymExpr::SBVVal)
          return nil
        end
      end

      if expr.is_a?(SymExpr::SIte)
        c = to_bv_sat(expr.cond, var_map, 1, sat)
        t = to_bv_sat(expr.then_v, var_map, w, sat)
        e = to_bv_sat(expr.else_v, var_map, w, sat)
        return nil if t.nil? || e.nil?

        return t.is_a?(Array) ? bv_ite(c, t, e, sat) : sat.add_ite(c, t, e)
      end

      nil
    end

    def self.solve_bv(path_cond, condition, raw_vars)
      sat = SatSolver.new
      var_map = {}
      raw_vars.keys.sort.each do |vname|
        sv = raw_vars[vname]
        if sv.kind == "bool"
          var_map[vname] = sat.new_var
        else
          vw = [64, [1, sv.width].max].min
          var_map[vname] = Array.new(vw) { sat.new_var }
        end
      end

      path_cond.each do |pc|
        lit = to_bv_sat(pc, var_map, 64, sat)
        return ["unknown", {}] if lit.nil?

        sat.add_true(lit)
      end
      goal = to_bv_sat(condition, var_map, 64, sat)
      return ["unknown", {}] if goal.nil?

      sat.add_false(goal)
      status, model = sat.solve
      return ["proved", {}] if status == :unsat
      return ["unknown", {}] if status == :unknown

      ce = {}
      raw_vars.keys.sort.each do |vname|
        sv = raw_vars[vname]
        if sv.kind == "bool"
          ce[vname] = model[var_map[vname]] ? "true" : "false"
        else
          bits = var_map[vname]
          v = 0
          bits.each_with_index { |b, i| v |= (1 << i) if model[b] }
          w = bits.length
          v -= (1 << w) if sv.signed && (v & (1 << (w - 1))) != 0
          ce[vname] = v.to_s
        end
      end
      ["refuted", ce]
    end

    # ── Linear Integer Arithmetic (LIA) Solver ──
    # A linear expression is a Hash mapping var_name (String) => Integer coeff,
    # plus :const (Integer) represented by key nil.
    # An inequality is a linear expression `lin` meaning `lin <= 0`.
    def self.lin_const(c)
      c == 0 ? {} : { nil => c }
    end

    def self.lin_var(name)
      { name => 1 }
    end

    def self.lin_add(a, b)
      res = a.dup
      b.each do |k, v|
        nv = (res[k] || 0) + v
        if nv == 0
          res.delete(k)
        else
          res[k] = nv
        end
      end
      res
    end

    def self.lin_scale(a, factor)
      return {} if factor == 0

      res = {}
      a.each { |k, v| res[k] = v * factor }
      res
    end

    def self.lin_sub(a, b)
      lin_add(a, lin_scale(b, -1))
    end

    def self.lin_is_const?(a)
      a.empty? || (a.length == 1 && a.key?(nil))
    end

    def self.lin_const_val(a)
      a.fetch(nil, 0)
    end

    def self.lin_div_exact(a, d)
      return nil if d == 0

      res = {}
      a.each do |k, v|
        return nil unless (v % d) == 0

        res[k] = v / d
      end
      res
    end

    def self.lin_gcd_normalize(a)
      non_const = a.reject { |k, _| k.nil? }
      return a if non_const.empty?

      g = non_const.values.map(&:abs).reduce(:gcd)
      return a if g <= 1

      res = {}
      non_const.each { |k, v| res[k] = v / g }
      c = a.fetch(nil, 0)
      # For integer `sum(a_i * x_i) + c <= 0`, dividing by g gives `floor_or_ceil`:
      # `sum((a_i/g) * x_i) <= floor(-c / g)` => `sum((a_i/g) * x_i) + ceil(c / g) <= 0`.
      nc = (c + g - 1).div(g)
      res[nil] = nc unless nc == 0
      res
    end

    # Context for rewriting arrays, constant divisions, and triangular sum terms
    # into fresh integer variables plus linear side-constraints.
    class LIAContext
      attr_reader :extra_constraints, :fresh_vars, :select_cache, :div_cache, :tri_cache

      def initialize
        @extra_constraints = [] # array of SymExpr bool formulas
        @fresh_vars = []
        @select_cache = {}
        @div_cache = {}
        @tri_cache = {}
        @counter = 0
      end

      def fresh(prefix = "lia_")
        @counter += 1
        name = "__#{prefix}#{@counter}"
        @fresh_vars << name
        SymExpr::SVar.new(name, "bv", 128, true)
      end

      def elim(expr)
        return expr if expr.is_a?(SymExpr::SBoolVal) || expr.is_a?(SymExpr::SBVVal) || expr.is_a?(SymExpr::SVar)

        if expr.is_a?(SymExpr::SArraySelect)
          arr = elim(expr.arr)
          idx = elim(expr.idx)
          if arr.is_a?(SymExpr::SArrayStore)
            base_arr = elim(arr.arr)
            st_idx = elim(arr.idx)
            st_val = elim(arr.val)
            return st_val if st_idx == idx

            return SymExpr::SIte.new(
              SymExpr::SBinOp.new("eq", st_idx, idx, 1),
              st_val,
              elim(SymExpr::SArraySelect.new(base_arr, idx))
            )
          end
          if arr.is_a?(SymExpr::SArrayRangeHavoc)
            old_a = elim(arr.old_arr)
            fresh_a = elim(arr.fresh_arr)
            lo = elim(arr.lo)
            hi = elim(arr.hi)
            in_rng = SymExpr.s_and(
              SymExpr::SBinOp.new("sle", lo, idx, 1),
              SymExpr::SBinOp.new("sle", idx, hi, 1)
            )
            return SymExpr::SIte.new(
              in_rng,
              elim(SymExpr::SArraySelect.new(fresh_a, idx)),
              elim(SymExpr::SArraySelect.new(old_a, idx))
            )
          end
          key = [arr, idx]
          return @select_cache[key] if @select_cache.key?(key)

          fv = fresh("sel_")
          @select_cache.each do |(pa, pi), pv|
            if pa == arr
              @extra_constraints << SymExpr.s_implies(
                SymExpr::SBinOp.new("eq", pi, idx, 1),
                SymExpr::SBinOp.new("eq", pv, fv, 1)
              )
            end
          end
          @select_cache[key] = fv
          return fv
        end

        if expr.is_a?(SymExpr::SUnOp)
          op = elim(expr.operand)
          if %w[sext zext trunc].include?(expr.op)
            return op
          end
          if expr.op == "neg" && op.is_a?(SymExpr::SBVVal)
            return SymExpr::SBVVal.new(-op.value, op.width)
          end
          return SymExpr::SUnOp.new(expr.op, op, expr.width, expr.signed)
        end

        if expr.is_a?(SymExpr::SBinOp)
          l = elim(expr.lhs)
          r = elim(expr.rhs)
          # Constant folding for arithmetic
          if l.is_a?(SymExpr::SBVVal) && r.is_a?(SymExpr::SBVVal)
            case expr.op
            when "add" then return SymExpr::SBVVal.new(l.value + r.value, 128)
            when "sub" then return SymExpr::SBVVal.new(l.value - r.value, 128)
            when "mul" then return SymExpr::SBVVal.new(l.value * r.value, 128)
            when "sdiv"
              return SymExpr::SBVVal.new(tdiv(l.value, r.value), 128) if r.value != 0
            when "srem"
              return SymExpr::SBVVal.new(l.value - tdiv(l.value, r.value) * r.value, 128) if r.value != 0
            when "udiv"
              return SymExpr::SBVVal.new(l.value.div(r.value), 128) if r.value > 0 && l.value >= 0
            when "urem"
              return SymExpr::SBVVal.new(l.value % r.value, 128) if r.value > 0 && l.value >= 0
            when "eq" then return SymExpr::SBoolVal.new(l.value == r.value)
            when "ne" then return SymExpr::SBoolVal.new(l.value != r.value)
            when "slt", "ult" then return SymExpr::SBoolVal.new(l.value < r.value)
            when "sle", "ule" then return SymExpr::SBoolVal.new(l.value <= r.value)
            when "sgt", "ugt" then return SymExpr::SBoolVal.new(l.value > r.value)
            when "sge", "uge" then return SymExpr::SBoolVal.new(l.value >= r.value)
            end
          end

          # Algebraic simplification: (x + c1) - c2 -> x + (c1 - c2), (x + c) - c -> x
          if expr.op == "sub" && l.is_a?(SymExpr::SBinOp) && l.op == "add" &&
             l.rhs.is_a?(SymExpr::SBVVal) && r.is_a?(SymExpr::SBVVal)
            diff_c = l.rhs.value - r.value
            return l.lhs if diff_c == 0

            return SymExpr::SBinOp.new("add", l.lhs, SymExpr::SBVVal.new(diff_c, 128), 128)
          end

          # Triangular sum pattern: `x * (x - 1) / 2` and `(x + 1) * x / 2`
          if expr.op == "sdiv" && r.is_a?(SymExpr::SBVVal) && r.value == 2
            tri = match_triangular(l)
            if tri
              base, shifted = tri
              fv = tri_var(base)
              if shifted
                # (base + 1) * base / 2 = base * (base - 1) / 2 + base
                return SymExpr::SBinOp.new("add", fv, base, 128)
              end
              return fv
            end
          end

          # Division / remainder by positive constant `c`:
          # sdiv/srem: l = c * q + rem, -(c-1) <= rem <= c-1, sign-consistent with l.
          if %w[sdiv srem].include?(expr.op) && r.is_a?(SymExpr::SBVVal) && r.value > 0
            c = r.value
            return l if expr.op == "sdiv" && c == 1
            return SymExpr::SBVVal.new(0, 128) if expr.op == "srem" && c == 1

            q, rem = div_rem_vars(l, c)
            return expr.op == "sdiv" ? q : rem
          end

          # Unsigned division / remainder by positive constant `c`:
          # udiv/urem: l = c * q + rem, 0 <= rem <= c - 1.
          if %w[udiv urem].include?(expr.op) && r.is_a?(SymExpr::SBVVal) && r.value > 0
            c = r.value
            return l if expr.op == "udiv" && c == 1
            return SymExpr::SBVVal.new(0, 128) if expr.op == "urem" && c == 1

            q, rem = udiv_urem_vars(l, c)
            return expr.op == "udiv" ? q : rem
          end

          return SymExpr::SBinOp.new(expr.op, l, r, expr.width, expr.signed)
        end

        if expr.is_a?(SymExpr::SIte)
          c = elim(expr.cond)
          t = elim(expr.then_v)
          e = elim(expr.else_v)
          return t if c.is_a?(SymExpr::SBoolVal) && c.value
          return e if c.is_a?(SymExpr::SBoolVal) && !c.value
          return t if t == e

          return SymExpr::SIte.new(c, t, e)
        end

        expr
      end

      private

      def tdiv(a, b)
        q = a.abs / b.abs
        (a < 0) ^ (b < 0) ? -q : q
      end

      def match_triangular(e)
        return nil unless e.is_a?(SymExpr::SBinOp) && e.op == "mul"

        a, b = e.lhs, e.rhs
        # base * (base - 1) or (base - 1) * base
        if b.is_a?(SymExpr::SBinOp) && b.op == "sub" && b.lhs == a &&
           b.rhs.is_a?(SymExpr::SBVVal) && b.rhs.value == 1
          return [a, false]
        end
        if a.is_a?(SymExpr::SBinOp) && a.op == "sub" && a.lhs == b &&
           a.rhs.is_a?(SymExpr::SBVVal) && a.rhs.value == 1
          return [b, false]
        end
        # (base + 1) * base or base * (base + 1)
        if a.is_a?(SymExpr::SBinOp) && a.op == "add" && a.lhs == b &&
           a.rhs.is_a?(SymExpr::SBVVal) && a.rhs.value == 1
          return [b, true]
        end
        if b.is_a?(SymExpr::SBinOp) && b.op == "add" && b.lhs == a &&
           b.rhs.is_a?(SymExpr::SBVVal) && b.rhs.value == 1
          return [a, true]
        end
        nil
      end

      def div_rem_vars(l, c)
        key = [l, c]
        return @div_cache[key] if @div_cache.key?(key)

        q = fresh("q_")
        rem = fresh("r_")
        @extra_constraints << SymExpr::SBinOp.new(
          "eq", l,
          SymExpr::SBinOp.new("add", SymExpr::SBinOp.new("mul", SymExpr::SBVVal.new(c, 128), q, 128), rem, 128),
          1
        )
        @extra_constraints << SymExpr::SBinOp.new("sge", rem, SymExpr::SBVVal.new(-(c - 1), 128), 1)
        @extra_constraints << SymExpr::SBinOp.new("sle", rem, SymExpr::SBVVal.new(c - 1, 128), 1)
        @extra_constraints << SymExpr.s_implies(
          SymExpr::SBinOp.new("sge", l, SymExpr::SBVVal.new(0, 128), 1),
          SymExpr::SBinOp.new("sge", rem, SymExpr::SBVVal.new(0, 128), 1)
        )
        @extra_constraints << SymExpr.s_implies(
          SymExpr::SBinOp.new("sle", l, SymExpr::SBVVal.new(0, 128), 1),
          SymExpr::SBinOp.new("sle", rem, SymExpr::SBVVal.new(0, 128), 1)
        )
        @div_cache[key] = [q, rem]
        [q, rem]
      end

      def udiv_urem_vars(l, c)
        key = [:udiv, l, c]
        return @div_cache[key] if @div_cache.key?(key)

        q = fresh("uq_")
        rem = fresh("ur_")
        @extra_constraints << SymExpr::SBinOp.new(
          "eq", l,
          SymExpr::SBinOp.new("add", SymExpr::SBinOp.new("mul", SymExpr::SBVVal.new(c, 128), q, 128), rem, 128),
          1
        )
        @extra_constraints << SymExpr::SBinOp.new("sge", rem, SymExpr::SBVVal.new(0, 128), 1)
        @extra_constraints << SymExpr::SBinOp.new("sle", rem, SymExpr::SBVVal.new(c - 1, 128), 1)
        @div_cache[key] = [q, rem]
        [q, rem]
      end

      def tri_var(base)
        return @tri_cache[base] if @tri_cache.key?(base)

        fv = fresh("tri_")
        @tri_cache.each do |prev_base, prev_fv|
          @extra_constraints << SymExpr.s_implies(
            SymExpr::SBinOp.new("eq", prev_base, base, 1),
            SymExpr::SBinOp.new("eq", prev_fv, fv, 1)
          )
        end
        zero = SymExpr::SBVVal.new(0, 128)
        @extra_constraints << SymExpr.s_implies(
          SymExpr::SBinOp.new("sge", base, zero, 1),
          SymExpr::SBinOp.new("sge", fv, zero, 1)
        )
        @extra_constraints << SymExpr.s_implies(
          SymExpr.s_and(
            SymExpr::SBinOp.new("sge", base, zero, 1),
            SymExpr::SBinOp.new("sle", base, SymExpr::SBVVal.new(1000, 128), 1)
          ),
          SymExpr::SBinOp.new("sle", fv, SymExpr::SBVVal.new(500_000, 128), 1)
        )
        @tri_cache[base] = fv
        fv
      end
    end

    def self.to_lin(expr)
      return lin_const(expr.value) if expr.is_a?(SymExpr::SBVVal)
      return lin_var(expr.name) if expr.is_a?(SymExpr::SVar)

      if expr.is_a?(SymExpr::SUnOp)
        inner = to_lin(expr.operand)
        return nil if inner.nil?

        case expr.op
        when "neg" then return lin_scale(inner, -1)
        when "sext", "zext", "trunc" then return inner
        end
      end
      if expr.is_a?(SymExpr::SBinOp)
        l = to_lin(expr.lhs)
        r = to_lin(expr.rhs)
        return nil if l.nil? || r.nil?

        case expr.op
        when "add" then return lin_add(l, r)
        when "sub" then return lin_sub(l, r)
        when "mul"
          return lin_scale(l, lin_const_val(r)) if lin_is_const?(r)
          return lin_scale(r, lin_const_val(l)) if lin_is_const?(l)
        end
      end
      nil
    end

    # Check satisfiability of a conjunction of linear inequalities (each `lin <= 0`).
    # Returns [:sat, model_hash], [:unsat, nil], or [:unknown, nil].
    def self.solve_lia_conjunction(ineqs, max_fm_steps: 200, branch_depth: 6)
      work = []
      ineqs.each do |l|
        norm = lin_gcd_normalize(l)
        if lin_is_const?(norm)
          return [:unsat, nil] if lin_const_val(norm) > 0

          next
        end
        work << norm
      end
      work.uniq!

      # Collect all variables
      vars = {}
      work.each { |l| l.each_key { |k| vars[k] = true unless k.nil? } }
      return [:sat, {}] if vars.empty?

      # Iterative interval propagation (fast path)
      lo = {}
      hi = {}
      20.times do
        changed = false
        work.each do |l|
          vkeys = l.keys.reject(&:nil?)
          if vkeys.length == 1
            v = vkeys[0]
            a = l[v]
            c = l.fetch(nil, 0)
            if a > 0
              # a * v + c <= 0  =>  v <= floor(-c / a)
              ub = (-c).div(a)
              if !hi.key?(v) || ub < hi[v]
                hi[v] = ub
                changed = true
              end
            else
              # a * v + c <= 0  =>  (-a) * v >= c  =>  v >= ceil(c / (-a))
              d = -a
              lb = (c + d - 1).div(d)
              if !lo.key?(v) || lb > lo[v]
                lo[v] = lb
                changed = true
              end
            end
            return [:unsat, nil] if lo.key?(v) && hi.key?(v) && lo[v] > hi[v]
          else
            # Propagate bounds when all other vars are bounded
            c = l.fetch(nil, 0)
            vkeys.each do |v|
              a = l[v]
              rest_min = c
              ok = true
              vkeys.each do |u|
                next if u == v

                au = l[u]
                if au > 0
                  if lo.key?(u)
                    rest_min += au * lo[u]
                  else
                    ok = false
                    break
                  end
                elsif hi.key?(u)
                  rest_min += au * hi[u]
                else
                  ok = false
                  break
                end
              end
              next unless ok

              if a > 0
                ub = (-rest_min).div(a)
                if !hi.key?(v) || ub < hi[v]
                  hi[v] = ub
                  changed = true
                end
              else
                d = -a
                lb = (rest_min + d - 1).div(d)
                if !lo.key?(v) || lb > lo[v]
                  lo[v] = lb
                  changed = true
                end
              end
              return [:unsat, nil] if lo.key?(v) && hi.key?(v) && lo[v] > hi[v]
            end
          end
        end
        break unless changed
      end

      # Substitute pinned variables (lo[v] == hi[v])
      pinned = {}
      lo.each do |v, lv|
        pinned[v] = lv if hi.key?(v) && hi[v] == lv
      end
      unless pinned.empty?
        sub_work = []
        work.each do |l|
          nl = {}
          c = l.fetch(nil, 0)
          l.each do |k, coeff|
            next if k.nil?

            if pinned.key?(k)
              c += coeff * pinned[k]
            else
              nl[k] = coeff
            end
          end
          nl[nil] = c unless c == 0
          if lin_is_const?(nl)
            return [:unsat, nil] if lin_const_val(nl) > 0

            next
          end
          sub_work << nl
        end
        st, sub_model = solve_lia_conjunction(sub_work, max_fm_steps: max_fm_steps)
        return [st, nil] unless st == :sat

        return [:sat, pinned.merge(sub_model)]
      end

      # Extract implicit equalities `l <= 0 && -l <= 0` and substitute if unit coeff exists.
      work_set = {}
      work.each { |l| work_set[l] = true }
      work.each do |l|
        neg_l = lin_scale(l, -1)
        next unless work_set.key?(neg_l)

        # Find a variable with coeff ±1
        eq_var = l.find { |k, v| !k.nil? && v.abs == 1 }&.first
        next unless eq_var

        # eq_var = (-1 / coeff) * rest
        coeff = l[eq_var]
        rhs = lin_scale(l.reject { |k, _| k == eq_var }, -coeff)
        sub_work = []
        work.each do |w|
          next if w == l || w == neg_l

          if w.key?(eq_var)
            nw = lin_add(w.reject { |k, _| k == eq_var }, lin_scale(rhs, w[eq_var]))
          else
            nw = w
          end
          if lin_is_const?(nw)
            return [:unsat, nil] if lin_const_val(nw) > 0

            next
          end
          sub_work << nw
        end
        st, sub_model = solve_lia_conjunction(sub_work, max_fm_steps: max_fm_steps)
        return [st, nil] unless st == :sat

        val = rhs.fetch(nil, 0)
        rhs.each { |k, v| val += v * sub_model.fetch(k, 0) unless k.nil? }
        return [:sat, sub_model.merge(eq_var => val)]
      end

      # Fourier-Motzkin elimination over remaining variables
      remaining = vars.keys.sort
      history = []
      cur = work
      steps = 0

      until remaining.empty?
        # Pick variable minimizing product (#pos * #neg)
        best_v = nil
        best_score = 1_000_000
        remaining.each do |v|
          p = cur.count { |l| l.fetch(v, 0) > 0 }
          n = cur.count { |l| l.fetch(v, 0) < 0 }
          score = p * n
          if score < best_score
            best_score = score
            best_v = v
          end
        end

        pos = cur.select { |l| l.fetch(best_v, 0) > 0 }
        neg = cur.select { |l| l.fetch(best_v, 0) < 0 }
        rest = cur.select { |l| l.fetch(best_v, 0) == 0 }

        history << [best_v, pos, neg]
        remaining.delete(best_v)

        next_cur = rest.dup
        pos.each do |pl|
          pa = pl[best_v]
          neg.each do |nl|
            na = -nl[best_v] # > 0
            steps += 1
            return [:unknown, nil] if steps > max_fm_steps

            g = pa.gcd(na)
            comb = lin_gcd_normalize(lin_add(lin_scale(pl, na / g), lin_scale(nl, pa / g)))
            if lin_is_const?(comb)
              return [:unsat, nil] if lin_const_val(comb) > 0

              next
            end
            next_cur << comb
          end
        end
        next_cur.uniq!
        return [:unknown, nil] if next_cur.length > 300

        cur = next_cur
      end

      # Witness reconstruction (exact integer check)
      model = {}
      history.reverse_each do |v, pos, neg|
        lb = nil
        ub = nil
        pos.each do |pl|
          # a * v + rest_val <= 0  =>  v <= floor(-rest_val / a)
          a = pl[v]
          rv = pl.fetch(nil, 0)
          pl.each { |k, coeff| rv += coeff * model.fetch(k, 0) unless k.nil? || k == v }
          bound = (-rv).div(a)
          ub = bound if ub.nil? || bound < ub
        end
        neg.each do |nl|
          # a * v + rest_val <= 0 with a < 0  =>  v >= ceil(rest_val / (-a))
          d = -nl[v]
          rv = nl.fetch(nil, 0)
          nl.each { |k, coeff| rv += coeff * model.fetch(k, 0) unless k.nil? || k == v }
          bound = (rv + d - 1).div(d)
          lb = bound if lb.nil? || bound > lb
        end
        if !lb.nil? && !ub.nil? && lb > ub
          # Rational-feasible but integer gap: branch on `v <= ub` vs `v >= lb`.
          return [:unknown, nil] if branch_depth <= 0

          left_c = { v => 1, nil => -ub }   # v <= ub
          right_c = { v => -1, nil => lb }  # v >= lb
          st1, m1 = solve_lia_conjunction(work + [left_c], max_fm_steps: max_fm_steps, branch_depth: branch_depth - 1)
          return [st1, m1] if st1 == :sat

          st2, m2 = solve_lia_conjunction(work + [right_c], max_fm_steps: max_fm_steps, branch_depth: branch_depth - 1)
          return [:unsat, nil] if st1 == :unsat && st2 == :unsat
          return [st2, m2] if st2 == :sat

          return [:unknown, nil]
        end
        model[v] = if !lb.nil?
                     lb
                   elsif !ub.nil?
                     ub
                   else
                     0
                   end
      end

      [:sat, model]
    end

    # Check satisfiability of a list of SymExpr boolean formulas (after array/div elim)
    # via boolean case-splitting + LIA leaf solver.
    def self.extract_ite(expr)
      return expr if expr.is_a?(SymExpr::SIte)
      if expr.is_a?(SymExpr::SUnOp)
        return extract_ite(expr.operand)
      end
      if expr.is_a?(SymExpr::SBinOp)
        return extract_ite(expr.lhs) || extract_ite(expr.rhs)
      end
      nil
    end

    def self.replace_expr(expr, target, repl)
      return repl if expr.equal?(target)
      return expr if expr.is_a?(SymExpr::SBoolVal) || expr.is_a?(SymExpr::SBVVal) || expr.is_a?(SymExpr::SVar)
      if expr.is_a?(SymExpr::SUnOp)
        return SymExpr::SUnOp.new(expr.op, replace_expr(expr.operand, target, repl), expr.width, expr.signed)
      end
      if expr.is_a?(SymExpr::SBinOp)
        return SymExpr::SBinOp.new(
          expr.op,
          replace_expr(expr.lhs, target, repl),
          replace_expr(expr.rhs, target, repl),
          expr.width, expr.signed
        )
      end
      if expr.is_a?(SymExpr::SIte)
        return SymExpr::SIte.new(
          replace_expr(expr.cond, target, repl),
          replace_expr(expr.then_v, target, repl),
          replace_expr(expr.else_v, target, repl)
        )
      end
      expr
    end

    def self.solve_lia_formulas(formulas, ineqs, bool_env, depth = 0, max_depth = 30)
      return [:unknown, nil] if depth > max_depth

      work_f = formulas.dup
      work_i = ineqs.dup
      work_b = bool_env.dup

      until work_f.empty?
        f = work_f.shift
        if f.is_a?(SymExpr::SBoolVal)
          return [:unsat, nil] unless f.value

          next
        end
        if f.is_a?(SymExpr::SVar) && f.kind == "bool"
          if work_b.key?(f.name)
            return [:unsat, nil] unless work_b[f.name]
          else
            work_b[f.name] = true
          end
          next
        end

        # Split any embedded ITE
        ite = extract_ite(f)
        if ite
          t_f = replace_expr(f, ite, ite.then_v)
          e_f = replace_expr(f, ite, ite.else_v)
          st, m = solve_lia_formulas([ite.cond, t_f] + work_f, work_i, work_b, depth + 1, max_depth)
          return [st, m] if st == :sat

          st2, m2 = solve_lia_formulas([SymExpr.s_not(ite.cond), e_f] + work_f, work_i, work_b, depth + 1, max_depth)
          return [:unsat, nil] if st == :unsat && st2 == :unsat
          return [st2, m2] if st2 == :sat

          return [:unknown, nil]
        end

        if f.is_a?(SymExpr::SUnOp)
          case f.op
          when "not"
            inner = f.operand
            if inner.is_a?(SymExpr::SBoolVal)
              return [:unsat, nil] if inner.value

              next
            end
            if inner.is_a?(SymExpr::SVar) && inner.kind == "bool"
              if work_b.key?(inner.name)
                return [:unsat, nil] if work_b[inner.name]
              else
                work_b[inner.name] = false
              end
              next
            end
            if inner.is_a?(SymExpr::SUnOp) && inner.op == "not"
              work_f.unshift(inner.operand)
              next
            end
            if inner.is_a?(SymExpr::SBinOp)
              case inner.op
              when "and"
                work_f.unshift(SymExpr.s_or(SymExpr.s_not(inner.lhs), SymExpr.s_not(inner.rhs)))
                next
              when "or"
                work_f.unshift(SymExpr.s_not(inner.lhs))
                work_f.unshift(SymExpr.s_not(inner.rhs))
                next
              when "implies"
                work_f.unshift(inner.lhs)
                work_f.unshift(SymExpr.s_not(inner.rhs))
                next
              when "eq" then work_f.unshift(SymExpr::SBinOp.new("ne", inner.lhs, inner.rhs, 1)); next
              when "ne" then work_f.unshift(SymExpr::SBinOp.new("eq", inner.lhs, inner.rhs, 1)); next
              when "slt", "ult" then work_f.unshift(SymExpr::SBinOp.new("sge", inner.lhs, inner.rhs, 1)); next
              when "sle", "ule" then work_f.unshift(SymExpr::SBinOp.new("sgt", inner.lhs, inner.rhs, 1)); next
              when "sgt", "ugt" then work_f.unshift(SymExpr::SBinOp.new("sle", inner.lhs, inner.rhs, 1)); next
              when "sge", "uge" then work_f.unshift(SymExpr::SBinOp.new("slt", inner.lhs, inner.rhs, 1)); next
              end
            end
            return [:unknown, nil]
          when "to_bool"
            work_f.unshift(SymExpr::SBinOp.new("ne", f.operand, SymExpr::SBVVal.new(0, 128), 1))
            next
          end
        end

        if f.is_a?(SymExpr::SBinOp)
          case f.op
          when "and"
            work_f.unshift(f.rhs)
            work_f.unshift(f.lhs)
            next
          when "implies"
            work_f.unshift(SymExpr.s_or(SymExpr.s_not(f.lhs), f.rhs))
            next
          when "or"
            # Quick check: prune before branching
            st_cur, = solve_lia_conjunction(work_i)
            return [:unsat, nil] if st_cur == :unsat

            st1, m1 = solve_lia_formulas([f.lhs] + work_f, work_i, work_b, depth + 1, max_depth)
            return [st1, m1] if st1 == :sat

            st2, m2 = solve_lia_formulas([f.rhs] + work_f, work_i, work_b, depth + 1, max_depth)
            return [:unsat, nil] if st1 == :unsat && st2 == :unsat
            return [st2, m2] if st2 == :sat

            return [:unknown, nil]
          when "eq", "ne"
            if SymExpr.s_is_bool(f.lhs) && SymExpr.s_is_bool(f.rhs)
              if f.op == "eq"
                a = SymExpr.s_and(f.lhs, f.rhs)
                b = SymExpr.s_and(SymExpr.s_not(f.lhs), SymExpr.s_not(f.rhs))
              else
                a = SymExpr.s_and(f.lhs, SymExpr.s_not(f.rhs))
                b = SymExpr.s_and(SymExpr.s_not(f.lhs), f.rhs)
              end
              work_f.unshift(SymExpr.s_or(a, b))
              next
            end
            l = to_lin(f.lhs)
            r = to_lin(f.rhs)
            return [:unknown, nil] if l.nil? || r.nil?

            diff = lin_sub(l, r)
            if f.op == "eq"
              work_i << diff
              work_i << lin_scale(diff, -1)
              next
            else
              # diff != 0  <=>  diff <= -1  OR  -diff <= -1
              st_cur, = solve_lia_conjunction(work_i)
              return [:unsat, nil] if st_cur == :unsat

              st1, m1 = solve_lia_formulas(work_f, work_i + [lin_add(diff, lin_const(1))], work_b, depth + 1, max_depth)
              return [st1, m1] if st1 == :sat

              st2, m2 = solve_lia_formulas(work_f, work_i + [lin_add(lin_scale(diff, -1), lin_const(1))], work_b, depth + 1, max_depth)
              return [:unsat, nil] if st1 == :unsat && st2 == :unsat
              return [st2, m2] if st2 == :sat

              return [:unknown, nil]
            end
          when "slt", "ult", "sle", "ule", "sgt", "ugt", "sge", "uge"
            l = to_lin(f.lhs)
            r = to_lin(f.rhs)
            return [:unknown, nil] if l.nil? || r.nil?

            diff = lin_sub(l, r)
            case f.op
            when "sle", "ule" then work_i << diff
            when "slt", "ult" then work_i << lin_add(diff, lin_const(1))
            when "sge", "uge" then work_i << lin_scale(diff, -1)
            when "sgt", "ugt" then work_i << lin_add(lin_scale(diff, -1), lin_const(1))
            end
            next
          end
        end

        return [:unknown, nil]
      end

      st, model = solve_lia_conjunction(work_i)
      return [st, nil] unless st == :sat

      combined = {}
      work_b.each { |k, v| combined[k] = v ? "true" : "false" }
      model.each { |k, v| combined[k] = v }
      [:sat, combined]
    end

    def self.solve_lia(path_cond, condition, raw_vars, param_types)
      ctx = LIAContext.new
      range_ineqs = []
      raw_vars.keys.sort.each do |vname|
        sv = raw_vars[vname]
        next if sv.kind == "bool"

        pty = param_types[vname]
        min_v = nil
        max_v = nil
        if pty.is_a?(Types::IntType)
          min_v = pty.min_value
          max_v = pty.max_value
        elsif [8, 16, 32, 64].include?(sv.width) && sv.signed
          min_v = -(1 << (sv.width - 1))
          max_v = (1 << (sv.width - 1)) - 1
        elsif [8, 16, 32, 64].include?(sv.width) && !sv.signed
          min_v = 0
          max_v = (1 << sv.width) - 1
        end
        unless min_v.nil?
          # v >= min_v  <=>  -v + min_v <= 0
          range_ineqs << { vname => -1, nil => min_v }
          # v <= max_v  <=>  v - max_v <= 0
          range_ineqs << { vname => 1, nil => -max_v }
        end
      end

      formulas = path_cond.map { |pc| ctx.elim(pc) }
      formulas << ctx.elim(SymExpr.s_not(condition))
      formulas = ctx.extra_constraints.map { |ec| ctx.elim(ec) } + formulas

      st, model = solve_lia_formulas(formulas, range_ineqs, {})
      return ["proved", {}] if st == :unsat
      return ["unknown", {}] if st == :unknown

      ce = {}
      raw_vars.keys.sort.each do |vname|
        if model.key?(vname)
          ce[vname] = model[vname].to_s
        end
      end
      if verify_lia_counterexample(path_cond, condition, ce) == :invalid
        return ["unknown", {}]
      end
      ["refuted", ce]
    end

    # ── Independent concrete counterexample evaluator ──
    # Returns true/false/Integer when the expression can be evaluated exactly under `env`,
    # or nil when an expression uses arrays, FP, or an unbound variable.
    def self.eval_ce(expr, env)
      return expr.value if expr.is_a?(SymExpr::SBoolVal)
      return expr.value if expr.is_a?(SymExpr::SBVVal)
      if expr.is_a?(SymExpr::SVar)
        return nil unless env.key?(expr.name)
        return env[expr.name]
      end
      if expr.is_a?(SymExpr::SUnOp)
        v = eval_ce(expr.operand, env)
        return nil if v.nil?
        case expr.op
        when "not" then return !v
        when "to_bool" then return v != 0
        when "neg" then return -v
        when "sext", "zext", "trunc" then return v
        end
        return nil
      end
      if expr.is_a?(SymExpr::SBinOp)
        l = eval_ce(expr.lhs, env)
        r = eval_ce(expr.rhs, env)
        return nil if l.nil? || r.nil?
        case expr.op
        when "and" then return l && r
        when "or" then return l || r
        when "implies" then return !l || r
        when "eq" then return l == r
        when "ne" then return l != r
        when "slt", "ult" then return l < r
        when "sle", "ule" then return l <= r
        when "sgt", "ugt" then return l > r
        when "sge", "uge" then return l >= r
        when "add" then return l + r
        when "sub" then return l - r
        when "mul" then return l * r
        when "sdiv"
          return nil if r == 0
          q = l.abs / r.abs
          return (l < 0) ^ (r < 0) ? -q : q
        when "srem"
          return nil if r == 0
          q = l.abs / r.abs
          q = -q if (l < 0) ^ (r < 0)
          return l - q * r
        when "udiv"
          return nil if r <= 0 || l < 0
          return l.div(r)
        when "urem"
          return nil if r <= 0 || l < 0
          return l % r
        end
        return nil
      end
      if expr.is_a?(SymExpr::SIte)
        c = eval_ce(expr.cond, env)
        return nil if c.nil?
        return eval_ce(c ? expr.then_v : expr.else_v, env)
      end
      nil
    end

    # Checks that a reported LIA counterexample truly satisfies all path conditions
    # and falsifies the goal. Returns :valid, :invalid, or :skip.
    def self.verify_lia_counterexample(path_cond, condition, ce)
      env = {}
      ce.each do |k, v|
        if v == "true"
          env[k] = true
        elsif v == "false"
          env[k] = false
        elsif v =~ /\A-?\d+\z/
          env[k] = v.to_i
        else
          return :skip
        end
      end
      path_cond.each do |pc|
        pv = eval_ce(pc, env)
        return :skip if pv.nil?
        return :invalid unless pv
      end
      cv = eval_ce(condition, env)
      return :skip if cv.nil?
      cv ? :invalid : :valid
    end

    # ── Batch entry point (drop-in replacement for LeanProver.solve_obligations_lean) ──
    def self.solve_obligations_self(func_vcs)
      results = {}
      ob_idx = 0

      func_vcs.each do |func, obs|
        param_types = {}
        func.params.each do |p|
          param_types[p.name] = p.ty if p.ty.is_a?(Types::IntType) || p.ty.is_a?(Types::BoolType)
        end

        obs.each do |ob|
          cur_idx = ob_idx
          ob_idx += 1

          if ob.condition.is_a?(SymExpr::SBoolVal)
            if ob.condition.value
              results[cur_idx] = ["proved", {}]
              next
            elsif ob.path_cond.empty?
              results[cur_idx] = ["refuted", {}]
              next
            end
          end

          raw_vars = {}
          raw_arrs = {}
          ob.path_cond.each { |pc| collect_vars(pc, raw_vars, raw_arrs) }
          collect_vars(ob.condition, raw_vars, raw_arrs)

          all_exprs = ob.path_cond + [ob.condition]
          use_fp = all_exprs.any? { |e| has_fp?(e) }
          has_bits = all_exprs.any? { |e| has_bitop?(e) }

          if use_fp
            results[cur_idx] = solve_fp(ob.path_cond, ob.condition, raw_vars)
          elsif has_bits
            results[cur_idx] = solve_bv(ob.path_cond, ob.condition, raw_vars)
          else
            # Try exact LIA first (fast for 32/64/128-bit arithmetic, arrays, sums).
            res = solve_lia(ob.path_cond, ob.condition, raw_vars, param_types)
            if res[0] == "unknown" && !all_exprs.any? { |e| has_array_or_div?(e) }
              res = solve_bv(ob.path_cond, ob.condition, raw_vars)
            end
            results[cur_idx] = res
          end
        end
      end

      results
    end
  end
end
