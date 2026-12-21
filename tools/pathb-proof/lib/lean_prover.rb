# Lean 4 batch theorem prover and counterexample extractor (no Z3 dependency).
require "open3"
require "tmpdir"
require_relative "sym_expr"
require_relative "types"

module PathbProof
  module LeanProver
    include SymExpr

    ROOT = File.expand_path("../../..", __dir__)
    LEAN_DIR = File.join(ROOT, "lean")
    NFCXX_IR_EXE = File.join(LEAN_DIR, ".lake", "build", "bin", "nfcxx_ir")
    LEAN_KEYWORDS = %w[in let if then else fun match with do return true false by].freeze

    def self.lean_ident(name)
      clean = name.gsub(/[^A-Za-z0-9_]/, "_")
      clean = "v_#{clean}" if clean.empty? || clean[0] =~ /\d/
      clean = "#{clean}_" if LEAN_KEYWORDS.include?(clean)
      clean
    end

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

    def self.has_bitop?(expr)
      if expr.is_a?(SymExpr::SBinOp)
        return true if %w[shl ashr lshr band bor bxor ult ule ugt uge].include?(expr.op)

        return has_bitop?(expr.lhs) || has_bitop?(expr.rhs)
      end
      if expr.is_a?(SymExpr::SUnOp)
        return true if %w[bnot trunc].include?(expr.op)

        return has_bitop?(expr.operand)
      end
      return has_bitop?(expr.cond) || has_bitop?(expr.then_v) || has_bitop?(expr.else_v) if expr.is_a?(SymExpr::SIte)

      false
    end

    def self.to_lean_int(expr, var_map, arr_map)
      return (expr.value ? "True" : "False") if expr.is_a?(SymExpr::SBoolVal)
      return "(#{expr.value} : Int)" if expr.is_a?(SymExpr::SBVVal)
      return var_map[expr.name] if expr.is_a?(SymExpr::SVar)
      return arr_map[expr.name] if expr.is_a?(SymExpr::SArrayVar)
      return "(#{to_lean_int(expr.arr, var_map, arr_map)} #{to_lean_int(expr.idx, var_map, arr_map)})" if expr.is_a?(SymExpr::SArraySelect)
      if expr.is_a?(SymExpr::SArrayStore)
        a = to_lean_int(expr.arr, var_map, arr_map)
        i = to_lean_int(expr.idx, var_map, arr_map)
        v = to_lean_int(expr.val, var_map, arr_map)
        return "(fun k => if k = #{i} then #{v} else #{a} k)"
      end
      if expr.is_a?(SymExpr::SArrayRangeHavoc)
        o = to_lean_int(expr.old_arr, var_map, arr_map)
        f = to_lean_int(expr.fresh_arr, var_map, arr_map)
        lo = to_lean_int(expr.lo, var_map, arr_map)
        hi = to_lean_int(expr.hi, var_map, arr_map)
        return "(Nfcxx.IR.Proof.arrayRangeHavoc #{o} #{f} #{lo} #{hi})"
      end
      if expr.is_a?(SymExpr::SUnOp)
        x = to_lean_int(expr.operand, var_map, arr_map)
        case expr.op
        when "sext", "zext", "trunc" then return x
        when "neg" then return "(-#{x})"
        when "not" then return "(¬ #{x})"
        when "to_bool" then return "(#{x} ≠ 0)"
        end
      end
      if expr.is_a?(SymExpr::SBinOp)
        l = to_lean_int(expr.lhs, var_map, arr_map)
        r = to_lean_int(expr.rhs, var_map, arr_map)
        case expr.op
        when "and" then return "(#{l} ∧ #{r})"
        when "or" then return "(#{l} ∨ #{r})"
        when "implies" then return "(#{l} → #{r})"
        when "eq" then return "(#{l} = #{r})"
        when "ne" then return "(#{l} ≠ #{r})"
        when "slt", "ult" then return "(#{l} < #{r})"
        when "sle", "ule" then return "(#{l} ≤ #{r})"
        when "sgt", "ugt" then return "(#{l} > #{r})"
        when "sge", "uge" then return "(#{l} ≥ #{r})"
        when "add" then return "(#{l} + #{r})"
        when "sub" then return "(#{l} - #{r})"
        when "mul" then return "(#{l} * #{r})"
        when "sdiv" then return "(#{l} / #{r})"
        when "srem" then return "(#{l} % #{r})"
        end
      end
      if expr.is_a?(SymExpr::SIte)
        c = to_lean_int(expr.cond, var_map, arr_map)
        t = to_lean_int(expr.then_v, var_map, arr_map)
        e = to_lean_int(expr.else_v, var_map, arr_map)
        return "(if #{c} then #{t} else #{e})"
      end
      "True"
    end

    def self.bv_lit(val, w)
      masked = val & ((1 << w) - 1)
      "(#{masked}##{w})"
    end

    def self.to_lean_bv(expr, var_map, w)
      return (expr.value ? "true" : "false") if expr.is_a?(SymExpr::SBoolVal)
      return bv_lit(expr.value, w) if expr.is_a?(SymExpr::SBVVal)
      if expr.is_a?(SymExpr::SVar)
        return var_map[expr.name] if expr.kind == "bool"

        vw = expr.width
        vname = var_map[expr.name]
        return vname if vw == w
        return (expr.signed ? "(#{vname}.signExtend #{w})" : "(#{vname}.zeroExtend #{w})") if vw < w

        return "(#{vname}.truncate #{w})"
      end
      if expr.is_a?(SymExpr::SUnOp)
        return "(!#{to_lean_bv(expr.operand, var_map, w)})" if expr.op == "not"
        if expr.op == "to_bool"
          ow = [SymExpr.s_width(expr.operand), w].max
          return "(#{to_lean_bv(expr.operand, var_map, ow)} != #{bv_lit(0, ow)})"
        end
        x = to_lean_bv(expr.operand, var_map, w)
        case expr.op
        when "neg" then return "(-#{x})"
        when "bnot" then return "(~~~#{x})"
        when "sext", "zext", "trunc" then return x
        end
      end
      if expr.is_a?(SymExpr::SBinOp)
        return "(#{to_lean_bv(expr.lhs, var_map, w)} && #{to_lean_bv(expr.rhs, var_map, w)})" if expr.op == "and"
        return "(#{to_lean_bv(expr.lhs, var_map, w)} || #{to_lean_bv(expr.rhs, var_map, w)})" if expr.op == "or"
        return "((!#{to_lean_bv(expr.lhs, var_map, w)}) || #{to_lean_bv(expr.rhs, var_map, w)})" if expr.op == "implies"

        if %w[eq ne slt sle sgt sge ult ule ugt uge].include?(expr.op)
          cw = [64, [SymExpr.s_width(expr.lhs), SymExpr.s_width(expr.rhs)].max].min
          l = to_lean_bv(expr.lhs, var_map, cw)
          r = to_lean_bv(expr.rhs, var_map, cw)
          if SymExpr.s_is_bool(expr.lhs) && SymExpr.s_is_bool(expr.rhs)
            return expr.op == "eq" ? "(#{l} == #{r})" : "(#{l} != #{r})"
          end
          zext_pair = (expr.lhs.is_a?(SymExpr::SUnOp) && expr.lhs.op == "zext") ||
                      (expr.rhs.is_a?(SymExpr::SUnOp) && expr.rhs.op == "zext")
          case expr.op
          when "eq" then return "(#{l} == #{r})"
          when "ne" then return "(#{l} != #{r})"
          when "slt" then return zext_pair ? "(#{l}.ult #{r})" : "(#{l}.slt #{r})"
          when "sle" then return zext_pair ? "(#{l}.ule #{r})" : "(#{l}.sle #{r})"
          when "sgt" then return zext_pair ? "(#{r}.ult #{l})" : "(#{r}.slt #{l})"
          when "sge" then return zext_pair ? "(#{r}.ule #{l})" : "(#{r}.sle #{l})"
          when "ult" then return "(#{l}.ult #{r})"
          when "ule" then return "(#{l}.ule #{r})"
          when "ugt" then return "(#{r}.ult #{l})"
          when "uge" then return "(#{r}.ule #{l})"
          end
        end

        l = to_lean_bv(expr.lhs, var_map, w)
        r = to_lean_bv(expr.rhs, var_map, w)
        case expr.op
        when "add" then return "(#{l} + #{r})"
        when "sub" then return "(#{l} - #{r})"
        when "mul" then return "(#{l} * #{r})"
        when "shl" then return "(#{l} <<< #{r})"
        when "ashr" then return "(BitVec.sshiftRight' #{l} #{r})"
        when "lshr" then return "(#{l} >>> #{r})"
        when "band" then return "(#{l} &&& #{r})"
        when "bor" then return "(#{l} ||| #{r})"
        when "bxor" then return "(#{l} ^^^ #{r})"
        end
      end
      if expr.is_a?(SymExpr::SIte)
        c = to_lean_bv(expr.cond, var_map, w)
        t = to_lean_bv(expr.then_v, var_map, w)
        e = to_lean_bv(expr.else_v, var_map, w)
        return "(if #{c} then #{t} else #{e})"
      end
      "true"
    end

    def self.fp_triple(expr, var_map)
      if expr.is_a?(SymExpr::SFPVal)
        nan = expr.value.nan? ? "true" : "false"
        inf = expr.value.infinite? ? "true" : "false"
        zero = expr.value == 0.0 ? "true" : "false"
        return [nan, inf, zero]
      end
      if expr.is_a?(SymExpr::SVar)
        lid = var_map[expr.name]
        return ["#{lid}_nan", "#{lid}_inf", "#{lid}_zero"]
      end
      return fp_triple(expr.operand, var_map) if expr.is_a?(SymExpr::SUnOp) && expr.op == "fp_neg"
      if expr.is_a?(SymExpr::SBinOp) && %w[fadd fsub fmul fdiv].include?(expr.op)
        ln, li, lz = fp_triple(expr.lhs, var_map)
        rn, ri, rz = fp_triple(expr.rhs, var_map)
        if expr.op == "fadd" || expr.op == "fsub"
          nan = "(#{ln} || #{rn} || (#{li} && #{ri}))"
          inf = "((!#{nan}) && (#{li} || #{ri}))"
          return [nan, inf, "false"]
        elsif expr.op == "fmul"
          nan = "(#{ln} || #{rn} || (#{li} && #{rz}) || (#{lz} && #{ri}))"
          inf = "((!#{nan}) && (#{li} || #{ri}))"
          zero = "((!#{nan}) && (#{lz} || #{rz}))"
          return [nan, inf, zero]
        else
          nan = "(#{ln} || #{rn} || (#{lz} && #{rz}) || (#{li} && #{ri}))"
          inf = "((!#{nan}) && (#{li} || #{rz}))"
          zero = "((!#{nan}) && (#{lz} || #{ri}))"
          return [nan, inf, zero]
        end
      end
      %w[true true true]
    end

    def self.to_lean_fp_cond(expr, var_map)
      return (expr.value ? "true" : "false") if expr.is_a?(SymExpr::SBoolVal)
      if expr.is_a?(SymExpr::SUnOp)
        case expr.op
        when "not" then return "(!#{to_lean_fp_cond(expr.operand, var_map)})"
        when "fp_isnan" then return fp_triple(expr.operand, var_map)[0]
        when "fp_isinf" then return fp_triple(expr.operand, var_map)[1]
        when "fp_isfinite"
          n, i, _ = fp_triple(expr.operand, var_map)
          return "((!#{n}) && (!#{i}))"
        end
      end
      if expr.is_a?(SymExpr::SBinOp)
        case expr.op
        when "and" then return "(#{to_lean_fp_cond(expr.lhs, var_map)} && #{to_lean_fp_cond(expr.rhs, var_map)})"
        when "or" then return "(#{to_lean_fp_cond(expr.lhs, var_map)} || #{to_lean_fp_cond(expr.rhs, var_map)})"
        when "implies" then return "((!#{to_lean_fp_cond(expr.lhs, var_map)}) || #{to_lean_fp_cond(expr.rhs, var_map)})"
        when "feq", "fne"
          _, _, lz = fp_triple(expr.lhs, var_map)
          return (expr.op == "fne" ? "(!#{lz})" : lz) if expr.rhs.is_a?(SymExpr::SFPVal) && expr.rhs.value == 0.0

          return "true"
        end
      end
      "true"
    end

    def self.find_lake
      ENV.fetch("PATH", "").split(File::PATH_SEPARATOR).each do |dir|
        cand = File.join(dir, "lake")
        return cand if File.executable?(cand) && !File.directory?(cand)
      end
      elan_lake = File.join(Dir.home, ".elan", "bin", "lake")
      File.file?(elan_lake) ? elan_lake : nil
    end

    def self.format_bv_counterexample(raw_val, _width, signed: true)
      m = /\A0x([0-9a-fA-F]+)#(\d+)\z/.match(raw_val)
      return raw_val unless m

      v = m[1].to_i(16)
      w = m[2].to_i
      v -= (1 << w) if signed && (v & (1 << (w - 1))) != 0
      v.to_s
    end

    def self.solve_obligations_lean(func_vcs, ir_text: "", emit_lean_path: nil)
      results = {}
      lean_lines = [
        "import NfcxxIR",
        "import Std.Tactic.BVDecide",
        "",
        "/-! Lean 4 verification conditions generated by `pathb-proof`",
        "    (modeled after https://github.com/faithandbrave/proof_cpp).",
        "-/",
        "",
        "namespace NfcxxProofRun",
        ""
      ]
      thm_spans = []
      ob_idx = 0

      func_vcs.each do |func, obs|
        param_types = {}
        func.params.each do |p|
          param_types[p.name] = p.ty if p.ty.is_a?(Types::IntType) || p.ty.is_a?(Types::BoolType)
        end
        lean_lines << "-- Function: #{func.demangled} [#{func.name}]"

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
          use_int = !use_fp && (ob.prefer_int || all_exprs.any? { |e| has_array_or_div?(e) }) && !all_exprs.any? { |e| has_bitop?(e) }

          var_map = {}
          rev_map = {}
          raw_vars.keys.sort.each do |vname|
            lid = lean_ident(vname)
            var_map[vname] = lid
            rev_map[lid] = vname
          end
          arr_map = {}
          raw_arrs.keys.sort.each { |aname| arr_map[aname] = lean_ident(aname) }

          thm_name = "vc_#{cur_idx}_#{lean_ident(func.demangled)}"
          start_line = lean_lines.length + 1

          if use_fp
            binders = []
            raw_vars.keys.sort.each do |vname|
              sv = raw_vars[vname]
              lid = var_map[vname]
              if sv.kind == "fp"
                binders.push("(#{lid}_nan : Bool)", "(#{lid}_inf : Bool)", "(#{lid}_zero : Bool)")
              else
                binders << "(#{lid} : Bool)"
              end
            end
            hyps = ob.path_cond.each_with_index.map { |pc, i| "(h_#{i} : #{to_lean_fp_cond(pc, var_map)} = true)" }
            goal = "#{to_lean_fp_cond(ob.condition, var_map)} = true"
            lean_lines << "theorem #{thm_name} #{(binders + hyps).join(' ')} : #{goal} := by"
            lean_lines << "  bv_decide"
          elsif use_int
            binders = []
            range_hyps = []
            raw_vars.keys.sort.each do |vname|
              sv = raw_vars[vname]
              lid = var_map[vname]
              if sv.kind == "bool"
                binders << "(#{lid} : Prop)"
              else
                binders << "(#{lid} : Int)"
                pty = param_types[vname]
                if pty.is_a?(Types::IntType)
                  range_hyps << "(h_rng_#{lid} : #{pty.min_value} ≤ #{lid} ∧ #{lid} ≤ #{pty.max_value})"
                elsif [8, 16, 32, 64].include?(sv.width) && sv.signed
                  smin = -(1 << (sv.width - 1))
                  smax = (1 << (sv.width - 1)) - 1
                  range_hyps << "(h_rng_#{lid} : #{smin} ≤ #{lid} ∧ #{lid} ≤ #{smax})"
                elsif [8, 16, 32, 64].include?(sv.width) && !sv.signed
                  umax = (1 << sv.width) - 1
                  range_hyps << "(h_rng_#{lid} : 0 ≤ #{lid} ∧ #{lid} ≤ #{umax})"
                end
              end
            end
            raw_arrs.keys.sort.each { |aname| binders << "(#{arr_map[aname]} : Int → Int)" }
            hyps = ob.path_cond.each_with_index.map { |pc, i| "(h_#{i} : #{to_lean_int(pc, var_map, arr_map)})" }
            goal = to_lean_int(ob.condition, var_map, arr_map)
            lean_lines << "theorem #{thm_name} #{(binders + range_hyps + hyps).join(' ')} : #{goal} := by"
            vlist = raw_vars.keys.sort.reject { |k| raw_vars[k].kind == "bool" }.map { |k| var_map[k] }
            if vlist.length <= 4
              vlist.each do |v1|
                vlist.each do |v2|
                  lean_lines << "  all_goals (try (have _heq : #{v1} = #{v2} := by omega; rw [_heq] at *))" unless v1 == v2
                end
              end
            end
            raw_vars.keys.sort.each do |vname|
              lid = var_map[vname]
              lean_lines << "  all_goals (try (have := Nfcxx.IR.Proof.sum_bound #{lid} (by omega) (by omega); omega))"
            end
            lean_lines << "  all_goals (try subst_vars)"
            lean_lines << "  all_goals (try (simp only [Nfcxx.IR.Proof.arrayRangeHavoc, ite_true, ite_false, Int.add_sub_cancel] at *))"
            lean_lines << "  all_goals (try (split <;> omega))"
            lean_lines << "  all_goals (try (rw [Nfcxx.IR.Proof.sum_step _ (by omega)]))"
            lean_lines << "  all_goals (try (first | rfl | omega))"
          else
            bv_w = 64
            binders = raw_vars.keys.sort.map do |vname|
              sv = raw_vars[vname]
              lid = var_map[vname]
              sv.kind == "bool" ? "(#{lid} : Bool)" : "(#{lid} : BitVec #{[64, sv.width].min})"
            end
            hyps = ob.path_cond.each_with_index.map { |pc, i| "(h_#{i} : #{to_lean_bv(pc, var_map, bv_w)} = true)" }
            goal = "#{to_lean_bv(ob.condition, var_map, bv_w)} = true"
            lean_lines << "theorem #{thm_name} #{(binders + hyps).join(' ')} : #{goal} := by"
            lean_lines << "  bv_decide"
          end

          end_line = lean_lines.length
          lean_lines << ""
          thm_spans << [start_line, end_line, cur_idx, rev_map, raw_vars]
        end
      end

      lean_lines << "end NfcxxProofRun"
      lean_lines << ""
      lean_src = lean_lines.join("\n")

      File.write(emit_lean_path, lean_src) if emit_lean_path
      return results if thm_spans.empty?

      lake = find_lake
      unless lake
        thm_spans.each { |_, _, idx, _, _| results[idx] = ["unknown", {}] }
        return results
      end

      env = ENV.to_h
      elan_bin = File.join(Dir.home, ".elan", "bin")
      env["PATH"] = "#{elan_bin}:#{env['PATH']}" unless env.fetch("PATH", "").include?(elan_bin)

      stdout_s = ""
      stderr_s = ""
      Dir.mktmpdir("pathb-lean-") do |tmp_dir|
        lean_path = File.join(tmp_dir, "ProofRun.lean")
        File.write(lean_path, lean_src)
        if !ir_text.empty? && File.file?(NFCXX_IR_EXE)
          ir_path = File.join(tmp_dir, "module.ir")
          File.write(ir_path, ir_text)
          Open3.capture3(env, NFCXX_IR_EXE, "proof", ir_path)
        end
        stdout_s, stderr_s, = Open3.capture3(env, lake, "env", "lean", lean_path, chdir: LEAN_DIR)
      end

      output = "#{stdout_s}\n#{stderr_s}"
      err_blocks = []
      cur_line = -1
      cur_msgs = []
      output.each_line do |line|
        line = line.chomp
        if (m = /\A.*ProofRun\.lean:(\d+):\d+:\s*error:\s*(.*)\z/.match(line))
          err_blocks << [cur_line, cur_msgs.join("\n")] unless cur_line == -1
          cur_line = m[1].to_i
          cur_msgs = [m[2]]
        elsif cur_line != -1
          if /\A.*ProofRun\.lean:\d+:\d+:/.match?(line)
            err_blocks << [cur_line, cur_msgs.join("\n")]
            cur_line = -1
            cur_msgs = []
          else
            cur_msgs << line
          end
        end
      end
      err_blocks << [cur_line, cur_msgs.join("\n")] unless cur_line == -1

      thm_spans.each do |start_l, end_l, idx, rev_map, raw_vars|
        matched = err_blocks.select { |el, _| el >= start_l && el <= end_l }.map { |_, msg| msg }
        if matched.empty?
          results[idx] = ["proved", {}]
        else
          ce = {}
          full_msg = matched.join("\n")
          full_msg.scan(/^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$/).each do |lid, val_s|
            orig = rev_map.fetch(lid, lid)
            sv = raw_vars[orig]
            signed = sv ? sv.signed : true
            ce[orig] = format_bv_counterexample(val_s.strip, sv ? sv.width : 32, signed: signed)
          end
          results[idx] = ["refuted", ce]
        end
      end

      results
    end
  end
end
