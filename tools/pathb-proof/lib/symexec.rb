# Symbolic execution and verification condition generator for Path B IR (solver-independent).
require_relative "ir_parse"
require_relative "spec"
require_relative "stdlib"
require_relative "sym_expr"
require_relative "types"

module PathbProof
  class UnsupportedConstruct < StandardError; end

  SPEC_BV_WIDTH = 128
  EH_SLOTS_STRUCTS = %w[__C8 __C2 __C7].freeze

  Obligation = Struct.new(:kind, :message, :condition, :path_cond, :loc, :stmt_text, :watched, :detail, :prefer_int) do
    def initialize(kind, message, condition, path_cond, loc = nil, stmt_text = "", watched = {}, detail = "", prefer_int = false)
      super
    end
  end

  PtrMeta = Struct.new(:base_id, :offset, :elem_size, :array_count, :is_local, :is_heap, :nonnull, :derived_from) do
    def initialize(base_id, offset = nil, elem_size = 1, array_count = nil, is_local = false, is_heap = false, nonnull = false, derived_from = nil)
      super
    end
  end

  ResourceInfo = Struct.new(:label, :qualifier, :alive, :loc)

  class State
    attr_accessor :path_cond, :regs, :slots, :slot_init, :slot_alive, :globals_val, :addr_meta,
                  :mem_arrays, :scalar_mem, :locks, :lock_order_edges, :resources, :owns,
                  :engaged, :sizes, :generations, :moved_from, :returned, :broken, :continued, :loc

    def initialize
      @path_cond = []
      @regs = {}
      @slots = {}
      @slot_init = {}
      @slot_alive = {}
      @globals_val = {}
      @addr_meta = {}
      @mem_arrays = {}
      @scalar_mem = {}
      @locks = []
      @lock_order_edges = []
      @resources = {}
      @owns = {}
      @engaged = {}
      @sizes = {}
      @generations = {}
      @moved_from = {}
      @returned = false
      @broken = false
      @continued = false
      @loc = nil
    end

    def clone_state
      s = State.new
      s.path_cond = @path_cond.dup
      s.regs = @regs.dup
      s.slots = @slots.dup
      s.slot_init = @slot_init.dup
      s.slot_alive = @slot_alive.dup
      s.globals_val = @globals_val.dup
      s.addr_meta = @addr_meta.dup
      s.mem_arrays = @mem_arrays.dup
      s.scalar_mem = @scalar_mem.dup
      s.locks = @locks.dup
      s.lock_order_edges = @lock_order_edges.dup
      s.resources = @resources.transform_values(&:dup)
      s.owns = @owns.dup
      s.engaged = @engaged.dup
      s.sizes = @sizes.dup
      s.generations = @generations.dup
      s.moved_from = @moved_from.dup
      s.returned = @returned
      s.broken = @broken
      s.continued = @continued
      s.loc = @loc
      s
    end
  end

  class Verifier
    include SymExpr

    attr_reader :obligations, :lock_edges, :trusted_externs, :unverified_externs, :used_stdlib,
                :bounded_loops, :loop_invariants_checked, :total_correctness

    def initialize(mod, env, specs, check_nan: false, default_unroll: 4)
      @mod = mod
      @env = env
      @specs = specs
      @check_nan = check_nan
      @default_unroll = default_unroll
      @ptr_width = env.target.pointer_width
      @fresh_counter = 0
      @address_taken = {}
      @obligations = []
      @lock_edges = []
      @trusted_externs = []
      @unverified_externs = []
      @used_stdlib = []
      @bounded_loops = 0
      @loop_invariants_checked = 0
      @total_correctness = false
    end

    def fresh(prefix, ty)
      @fresh_counter += 1
      name = "#{prefix}_#{@fresh_counter}"
      return SymExpr::SVar.new(name, "bool", 1, false) if ty.is_a?(Types::BoolType)
      return SymExpr::SVar.new(name, "int", ty.width, ty.signed) if ty.is_a?(Types::IntType)
      return SymExpr::SVar.new(name, "fp", ty.width, true) if ty.is_a?(Types::FloatType)

      SymExpr::SVar.new(name, "ptr", @ptr_width, false)
    end

    def fresh_bv(prefix, width, signed: true)
      @fresh_counter += 1
      SymExpr::SVar.new("#{prefix}_#{@fresh_counter}", "int", width, signed)
    end

    def base_addr_bv(base_id)
      SymExpr::SVar.new("addr_#{base_id}", "ptr", @ptr_width, false)
    end

    def eh_slot?(slot_ty)
      slot_ty.is_a?(Types::StructType) && EH_SLOTS_STRUCTS.include?(slot_ty.name)
    end

    def eh_stmt?(node)
      if node.is_a?(Sym)
        return node.name == "__curr_eh_stack_entry" || node.name == "__eh_curr_region"
      end
      if node.is_a?(Array)
        node.each { |child| return true if eh_stmt?(child) }
      end
      false
    end

    def guarded_by_map
      out = {}
      @mod.globals.each do |gname, gv|
        gv.annotations.each do |ann|
          out[gname] = ann.split(":", 2)[1].strip if ann.start_with?("guarded_by:")
        end
      end
      out
    end

    def find_spec(mangled)
      dm = IRParse.demangle(mangled)
      file_spec = @specs[mangled] || @specs[dm]
      fn = @mod.functions[mangled]
      decl = @mod.fn_decls[mangled]
      anns = fn ? fn.annotations : (decl ? decl.annotations : [])
      params = fn ? fn.params.map { |p| [p.ty.to_s, p.name] } : []
      src_spec = anns.empty? ? nil : Spec.parse_contract_annotations(anns, dm, params)
      merged = Spec.merge_specs(file_spec, src_spec)
      return [merged, nil] if merged

      std = Stdlib.lookup(mangled)
      return [std[0], std[1]] if std

      [nil, nil]
    end

    def noexcept?(func, spec)
      return true if func.is_noexcept

      if spec
        spec.of_kind("throws").each do |c|
          return true if c.expr.is_a?(Spec::Ref) && c.expr.name == "false"
        end
      end
      false
    end

    def verify_function(func, spec)
      @obligations = []
      @bounded_loops = 0
      @loop_invariants_checked = 0
      @guarded_by = guarded_by_map
      @cur_func = func
      @cur_spec = spec
      @cur_noexcept = noexcept?(func, spec)

      state = State.new
      watched = {}

      func.params.each do |p|
        val = if p.ty.is_a?(Types::IntType)
                SymExpr::SVar.new(p.name, "int", p.ty.width, p.ty.signed)
              elsif p.ty.is_a?(Types::BoolType)
                SymExpr::SVar.new(p.name, "bool", 1, false)
              elsif p.ty.is_a?(Types::FloatType)
                SymExpr::SVar.new(p.name, "fp", p.ty.width, true)
              else
                SymExpr::SVar.new(p.name, "ptr", @ptr_width, false)
              end
        state.regs[p.reg] = [p.ty, val]
        watched[p.name] = val
        next unless p.ty.is_a?(Types::PtrType)

        meta = PtrMeta.new("param:#{p.name}", SymExpr::SBVVal.new(0, @ptr_width), 1, nil, false, false, p.is_nonnull)
        state.addr_meta["reg:#{p.reg}"] = meta
        state.path_cond << SymExpr::SBinOp.new("ne", val, SymExpr::SBVVal.new(0, @ptr_width), 1) if p.is_nonnull
        eng = SymExpr::SVar.new("#{p.name}.engaged", "bool", 1, false)
        state.engaged[meta.base_id] = eng
        watched["#{p.name}.engaged"] = eng
        sz = SymExpr::SVar.new("#{p.name}.size", "int", 64, false)
        state.sizes[meta.base_id] = sz
        watched["#{p.name}.size"] = sz
      end

      func.slots.each do |sname, slot|
        next if eh_slot?(slot.ty)

        state.slot_alive[sname] = true
        if slot.ty.is_a?(Types::StructType)
          bid = "slot:#{sname}"
          state.engaged[bid] ||= SymExpr::SVar.new("#{sname}.engaged", "bool", 1, false)
          state.sizes[bid] ||= SymExpr::SVar.new("#{sname}.size", "int", 64, false)
        end
        if slot.ty.is_a?(Types::ArrayType) && !slot.ty.count.nil?
          elem_w = 64
          elem_w = slot.ty.element.width if slot.ty.element.is_a?(Types::IntType) || slot.ty.element.is_a?(Types::FloatType)
          state.mem_arrays["slot:#{sname}"] = [elem_w, SymExpr::SArrayVar.new("arr_#{sname}", elem_w)]
        end
      end

      @watched = watched

      if spec
        (spec.of_kind("assume") + spec.of_kind("requires")).each do |cl|
          state.path_cond << eval_spec_bool(cl.expr, state, func)
        end
      end

      @entry_decreases = []
      if spec
        spec.of_kind("decreases").each do |cl|
          @entry_decreases << [cl, eval_spec_int(cl.expr, state, func)] if cl.label.nil?
        end
      end

      @loop_counter = 0
      out_states = exec_stmts(func.body, state)

      out_states.each do |st|
        check_exit_state(st)
        @lock_edges.concat(st.lock_order_edges)
      end

      has_decreases = spec && !spec.of_kind("decreases").empty?
      @total_correctness = has_decreases && @bounded_loops == 0
    end

    def check_exit_state(st)
      st.locks.each do |lk|
        @obligations << Obligation.new(
          "lock leak",
          "forgotten lock release: `#{lk}` is still held on leaving the function",
          SymExpr::SBoolVal.new(false),
          st.path_cond.dup,
          st.loc,
          "",
          @watched.dup
        )
      end
      st.resources.each_value do |res|
        next unless res.alive

        @obligations << Obligation.new(
          "resource leak",
          "forgotten release of storage: #{res.label}",
          SymExpr::SBoolVal.new(false),
          st.path_cond.dup,
          st.loc,
          "",
          @watched.dup
        )
      end
    end

    def add_ob(kind, msg, cond, st, detail = "", prefer_int: false)
      @obligations << Obligation.new(kind, msg, cond, st.path_cond.dup, st.loc, "", @watched.dup, detail, prefer_int)
    end

    def merge_compatible_live(states, base_pc_len, cond_bool = nil)
      live = []
      done = []
      states.each do |st|
        if st.returned || st.broken || st.continued
          done << st
        else
          live << st
        end
      end
      return states if live.length <= 1

      s0 = live[0]
      sig0 = [
        s0.locks, s0.owns, s0.slot_alive, s0.slot_init,
        s0.resources.transform_values(&:alive), s0.engaged.keys.sort, s0.generations, s0.moved_from
      ]
      all_compat = live[1..].all? do |st|
        [
          st.locks, st.owns, st.slot_alive, st.slot_init,
          st.resources.transform_values(&:alive), st.engaged.keys.sort, st.generations, st.moved_from
        ] == sig0
      end
      return states unless all_compat

      merged = s0.clone_state
      merged.path_cond = s0.path_cond[0...base_pc_len] || []
      all_edges = {}
      live.each { |st| st.lock_order_edges.each { |e| all_edges[e] = true } }
      merged.lock_order_edges = all_edges.keys

      # Merge slots
      all_slots = {}
      live.each { |st| st.slots.each_key { |k| all_slots[k] = true } }
      all_slots.each_key do |k|
        vals = live.map { |st| st.slots[k] }
        next if vals.uniq.length <= 1

        ty = vals.compact[0]&.first
        if live.length == 2 && cond_bool && vals[0] && vals[1] && vals[0][1] && vals[1][1] &&
           SymExpr.s_is_bool(vals[0][1]) == SymExpr.s_is_bool(vals[1][1]) &&
           SymExpr.s_is_fp(vals[0][1]) == SymExpr.s_is_fp(vals[1][1])
          merged.slots[k] = [ty, SymExpr::SIte.new(cond_bool, vals[0][1], vals[1][1])]
        else
          merged.slots[k] = [ty, fresh("merge_#{k}", ty)]
        end
      end

      # Merge regs
      common_regs = s0.regs.keys
      live[1..].each { |st| common_regs &= st.regs.keys }
      new_regs = {}
      common_regs.each do |k|
        vals = live.map { |st| st.regs[k] }
        if vals.uniq.length <= 1
          new_regs[k] = vals[0]
        else
          ty = vals[0][0]
          if live.length == 2 && cond_bool &&
             SymExpr.s_is_bool(vals[0][1]) == SymExpr.s_is_bool(vals[1][1]) &&
             SymExpr.s_is_fp(vals[0][1]) == SymExpr.s_is_fp(vals[1][1])
            new_regs[k] = [ty, SymExpr::SIte.new(cond_bool, vals[0][1], vals[1][1])]
          else
            new_regs[k] = [ty, fresh("merge_reg_#{k}", ty)]
          end
        end
      end
      merged.regs = new_regs

      # Merge globals_val
      all_globs = {}
      live.each { |st| st.globals_val.each_key { |k| all_globs[k] = true } }
      all_globs.each_key do |k|
        vals = live.map { |st| st.globals_val[k] }
        next if vals.uniq.length <= 1

        ty = vals.compact[0]&.first
        merged.globals_val[k] = [ty, fresh("merge_g_#{k}", ty)]
      end

      # Merge sizes & mem_arrays conservatively
      s0.sizes.each_key do |k|
        vals = live.map { |st| st.sizes[k] }
        merged.sizes[k] = fresh("merge_sz_#{k}", Types::IntType.new(64, false)) if vals.uniq.length > 1
      end
      s0.mem_arrays.each_key do |k|
        vals = live.map { |st| st.mem_arrays[k] }
        merged.mem_arrays[k] = SymExpr::SArrayVar.new("merge_arr_#{k}_#{@fresh_counter += 1}", 32) if vals.uniq.length > 1
      end
      s0.scalar_mem.each_key do |k|
        vals = live.map { |st| st.scalar_mem[k] }
        merged.scalar_mem.delete(k) if vals.uniq.length > 1
      end
      merged.addr_meta = s0.addr_meta.select { |k, v| live.all? { |st| st.addr_meta[k] == v } }

      [merged] + done
    end

    def exec_stmts(stmts, state)
      states = [state]
      exited = []
      stmts.each do |stmt|
        next_states = []
        states.each do |st|
          if st.returned || st.broken || st.continued
            exited << st
            next
          end
          exec_stmt(stmt, st).each do |ns|
            if ns.returned || ns.broken || ns.continued
              exited << ns
            else
              next_states << ns
            end
          end
        end
        states = next_states
        break if states.empty?
        if states.length > 64
          raise UnsupportedConstruct, "path explosion (exceeded 64 active states)"
        end
      end
      states.concat(exited)
      states
    end

    def exec_stmt(stmt, st)
      return [st] unless stmt.is_a?(Array) && !stmt.empty?
      return [st] if eh_stmt?(stmt)

      tag = stmt[0].to_s
      case tag
      when "loc"
        if stmt.length >= 3
          fname = stmt[1].is_a?(Str) ? stmt[1].value : stmt[1].to_s
          st.loc = [fname, stmt[2].to_s.to_i]
        end
        [st]
      when "likely", "unlikely", "label"
        [st]
      when "decl"
        st.slot_alive[stmt[1].name] = true if stmt.length >= 2 && stmt[1].is_a?(Sym) && stmt[1].sigil == "$"
        [st]
      when "scope-end"
        if stmt.length >= 2 && stmt[1].is_a?(Sym) && stmt[1].sigil == "$"
          sname = stmt[1].name
          st.slot_alive.delete(sname)
          bid = "slot:#{sname}"
          if st.owns.key?(bid)
            okind, target = st.owns.delete(bid)
            if okind == "lock"
              st.locks.delete(target)
            elsif okind == "heap" && st.resources.key?(target)
              st.resources[target].alive = false
            end
          end
        end
        [st]
      when "block"
        exec_stmts(stmt[1..], st)
      when "let"
        if stmt.length >= 4
          reg = stmt[1].to_s
          ty = Types.parse_type(stmt[2], @mod.layout)
          val, meta = eval_rval(stmt[3], ty, st)
          st.regs[reg] = [ty, val]
          st.addr_meta["reg:#{reg}"] = meta if meta
        end
        [st]
      when "set"
        if stmt.length >= 3
          reg = stmt[1].to_s
          ty = st.regs.key?(reg) ? st.regs[reg][0] : Types::IntType.new(true, 32)
          val, meta = eval_op(stmt[2], st)
          st.regs[reg] = [ty, val]
          if meta
            st.addr_meta["reg:#{reg}"] = meta
          else
            st.addr_meta.delete("reg:#{reg}")
          end
        end
        [st]
      when "store"
        if stmt.length >= 4
          ty = Types.parse_type(stmt[1], @mod.layout)
          val, val_meta = eval_op(stmt[3], st)
          do_store(ty, stmt[2], val, val_meta, st)
        end
        [st]
      when "copy"
        if stmt.length >= 4
          meta = stmt[2].is_a?(Sym) ? resolve_addr_meta(stmt[2], st) : eval_op(stmt[2], st)[1]
          if meta
            forget_param_cells(st, except: meta.base_id) unless meta.base_id.start_with?("slot:")
            havoc_base(meta.base_id, st)
          else
            forget_reachable(st)
          end
          st.slot_init[stmt[2].name] = true if stmt[2].is_a?(Sym) && stmt[2].sigil == "$"
        end
        [st]
      when "eval"
        eval_rval(stmt[1], Types::VoidType.new, st) if stmt.length >= 2
        [st]
      when "bounds"
        if stmt.length >= 3
          idx_val, = eval_op(stmt[1], st)
          cnt_val, = eval_op(stmt[2], st)
          w = [SymExpr.s_width(idx_val), SymExpr.s_width(cnt_val), 64].max
          idx_w = SymExpr.s_sext(idx_val, w)
          cnt_w = SymExpr.s_zext(cnt_val, w)
          cond = SymExpr.s_and(
            SymExpr::SBinOp.new("sge", idx_w, SymExpr::SBVVal.new(0, w), 1),
            SymExpr::SBinOp.new("slt", idx_w, cnt_w, 1)
          )
          add_ob("undefined behaviour: out-of-bounds access", "array index out of bounds", cond, st)
        end
        [st]
      when "nonnull"
        if stmt.length >= 2
          ptr_val, meta = eval_op(stmt[1], st)
          pw = SymExpr.s_width(ptr_val)
          add_ob("undefined behaviour: dereference of a null pointer", "pointer may be null",
                 SymExpr::SBinOp.new("ne", ptr_val, SymExpr::SBVVal.new(0, pw), 1), st)
          if meta
            check_ptr_alive(meta, "dereference", st)
            if meta.derived_from
              cbase, gen = meta.derived_from
              if st.generations.fetch(cbase, 0) != gen
                add_ob("undefined behaviour: use of invalidated reference",
                       "reference/iterator used after container modification",
                       SymExpr::SBoolVal.new(false), st)
              end
            end
          end
        end
        [st]
      when "if"
        if stmt.length >= 3
          cond_val, = eval_op(stmt[1], st)
          cond_bool = to_bool(cond_val)
          then_stmts = stmt[2].is_a?(Array) && stmt[2][0].to_s == "then" ? stmt[2][1..] : []
          else_stmts = stmt.length >= 4 && stmt[3].is_a?(Array) && stmt[3][0].to_s == "else" ? stmt[3][1..] : []
          base_pc_len = st.path_cond.length
          st_then = st.clone_state
          st_then.path_cond << cond_bool
          out_then = exec_stmts(then_stmts, st_then)
          st_else = st.clone_state
          st_else.path_cond << SymExpr.s_not(cond_bool)
          out_else = exec_stmts(else_stmts, st_else)
          return merge_compatible_live(out_then + out_else, base_pc_len, cond_bool)
        end
        [st]
      when "loop"
        exec_loop(stmt, st)
      when "break"
        st.broken = true
        [st]
      when "continue"
        st.continued = true
        [st]
      when "return"
        ret_val = nil
        if stmt.length >= 2
          ret_val, ret_meta = eval_op(stmt[1], st)
          if ret_meta && ret_meta.is_local
            add_ob("undefined behaviour: returning a pointer to an object whose lifetime ends",
                   "returning pointer to local `#{ret_meta.base_id.delete_prefix('slot:')}`",
                   SymExpr::SBoolVal.new(false), st)
          end
          st.resources[ret_meta.base_id].alive = false if ret_meta && ret_meta.is_heap && st.resources.key?(ret_meta.base_id)
        end
        if @cur_spec
          @cur_spec.of_kind("ensures").each do |cl|
            cond = eval_spec_bool(cl.expr, st, @cur_func, result_val: ret_val, result_name: cl.result_name)
            add_ob("postcondition", "postcondition `#{cl.source}`", cond, st, "", prefer_int: true)
          end
        end
        st.returned = true
        [st]
      when "unreachable"
        msg = stmt.length >= 2 && stmt[1].to_s == "missing-return" ? "control reaches end of non-void function" : "reaching unreachable code"
        add_ob("undefined behaviour: unreachable", msg, SymExpr::SBoolVal.new(false), st)
        st.returned = true
        [st]
      when "switch"
        stmt.length >= 3 ? exec_switch(stmt, st) : [st]
      else
        [st]
      end
    end

    def exec_switch(stmt, st)
      sel_val, = eval_op(stmt[1], st)
      body_form = stmt[2]
      body_stmts = body_form.is_a?(Array) && body_form[0].to_s == "body" ? body_form[1..] : []
      arms = []
      cur_conds = []
      cur_stmts = []
      is_default = false
      body_stmts.each do |s|
        if s.is_a?(Array) && !s.empty? && s[0].to_s == "case"
          unless cur_stmts.empty?
            arms << [cur_conds, cur_stmts]
            cur_conds = []
            cur_stmts = []
          end
          cval, = eval_op(s[1], st)
          cur_conds << SymExpr::SBinOp.new("eq", sel_val, SymExpr.s_sext(cval, SymExpr.s_width(sel_val)), 1)
        elsif s.is_a?(Array) && !s.empty? && s[0].to_s == "default"
          unless cur_stmts.empty?
            arms << [cur_conds, cur_stmts]
            cur_conds = []
            cur_stmts = []
          end
          is_default = true
        else
          cur_stmts << s
        end
      end
      arms << [cur_conds, cur_stmts] if !cur_stmts.empty? || !cur_conds.empty?
      return [st] if arms.empty?

      out = []
      all_case_conds = []
      arms.each do |conds, arm_stmts|
        all_case_conds.concat(conds)
        arm_st = st.clone_state
        if !conds.empty?
          arm_st.path_cond << SymExpr.s_or(*conds)
        elsif is_default && !all_case_conds.empty?
          arm_st.path_cond << SymExpr.s_not(SymExpr.s_or(*all_case_conds))
        end
        res = exec_stmts(arm_stmts, arm_st)
        res.each { |r| r.broken = false }
        out.concat(res)
      end
      merge_compatible_live(out, st.path_cond.length)
    end

    def exec_loop(stmt, st)
      @loop_counter += 1
      loop_idx = @loop_counter
      body_stmts = []
      step_stmts = []
      stmt[1..].each do |sub|
        next unless sub.is_a?(Array) && !sub.empty?

        if sub[0].to_s == "body"
          body_stmts = sub[1..]
        elsif sub[0].to_s == "step"
          step_stmts = sub[1..]
        end
      end

      invs = @cur_spec ? @cur_spec.invariants_for(loop_idx) : []
      decs = @cur_spec ? @cur_spec.decreases_for(loop_idx) : []
      unroll_n = @cur_spec ? @cur_spec.unroll : nil

      unless invs.empty?
        @loop_invariants_checked += 1
        invs.each do |inv|
          cond = eval_spec_bool(inv.expr, st, @cur_func)
          add_ob("loop invariant (base)", "loop invariant `#{inv.source}` on entry", cond, st, "", prefer_int: true)
        end

        prefix_stmts, cond_expr, rest_body = split_loop_cond(body_stmts)
        mod_slots, mod_globals = collect_modified(body_stmts + step_stmts)
        step_st = st.clone_state
        havoc_modified(step_st, mod_slots, mod_globals)
        invs.each { |inv| step_st.path_cond << eval_spec_bool(inv.expr, step_st, @cur_func) }

        if cond_expr
          exec_stmts(prefix_stmts, step_st).each do |ps|
            cval, = eval_op(cond_expr, ps)
            ps.path_cond << to_bool(cval)
            step_st = ps
          end
        end

        dec_before = decs.map { |d| [d, eval_spec_int(d.expr, step_st, @cur_func)] }
        dec_before.each do |d, mb|
          add_ob("termination (lower bound)", "measure `#{d.source}` >= 0",
                 SymExpr::SBinOp.new("sge", mb, SymExpr::SBVVal.new(0, SPEC_BV_WIDTH), 1), step_st, "", prefer_int: true)
        end

        after_body = exec_stmts(rest_body, step_st)
        after_body.each do |ab|
          next if ab.returned || ab.broken

          ab.continued = false
          exec_stmts(step_stmts, ab).each do |ast_st|
            next if ast_st.returned || ast_st.broken

            invs.each do |inv|
              icond = eval_spec_bool(inv.expr, ast_st, @cur_func)
              add_ob("loop invariant (preservation)", "loop invariant `#{inv.source}` preserved", icond, ast_st, "", prefer_int: true)
            end
            dec_before.each do |d, mb|
              ma = eval_spec_int(d.expr, ast_st, @cur_func)
              add_ob("termination (decreases)", "measure `#{d.source}` decreases",
                     SymExpr::SBinOp.new("slt", ma, mb, 1), ast_st, "", prefer_int: true)
            end
          end
        end

        exit_st = st.clone_state
        havoc_modified(exit_st, mod_slots, mod_globals)
        invs.each { |inv| exit_st.path_cond << eval_spec_bool(inv.expr, exit_st, @cur_func) }
        if cond_expr
          exec_stmts(prefix_stmts, exit_st).each do |ps|
            cval, = eval_op(cond_expr, ps)
            ps.path_cond << SymExpr.s_not(to_bool(cval))
            exit_st = ps
          end
        end
        return [exit_st]
      end

      @bounded_loops += 1
      limit = unroll_n.nil? ? @default_unroll : unroll_n
      active = [st]
      exited = []
      limit.times do
        next_active = []
        active.each do |cur|
          exec_stmts(body_stmts, cur).each do |ab|
            if ab.returned
              exited << ab
            elsif ab.broken
              ab.broken = false
              exited << ab
            else
              ab.continued = false
              exec_stmts(step_stmts, ab).each do |s_st|
                if s_st.returned
                  exited << s_st
                elsif s_st.broken
                  s_st.broken = false
                  exited << s_st
                else
                  s_st.continued = false
                  next_active << s_st
                end
              end
            end
          end
        end
        active = next_active
        break if active.empty?
      end
      exited.concat(active)
      exited
    end

    def split_loop_cond(body_stmts)
      body_stmts.each_with_index do |s, j|
        if s.is_a?(Array) && s.length >= 4 && s[0].to_s == "if"
          then_b = s[2]
          else_b = s[3]
          if then_b.is_a?(Array) && then_b.length == 1 && then_b[0].to_s == "then" &&
             else_b.is_a?(Array) && else_b.length == 2 && else_b[0].to_s == "else" &&
             else_b[1].is_a?(Array) && !else_b[1].empty? && else_b[1][0].to_s == "break"
            return [body_stmts[0...j], s[1], body_stmts[(j + 1)..]]
          end
        elsif s.is_a?(Array) && !s.empty? && !%w[loc likely unlikely let].include?(s[0].to_s)
          break
        end
      end
      [[], nil, body_stmts]
    end

    def collect_modified(stmts)
      slots = {}
      globs = {}
      walk = lambda do |node|
        return unless node.is_a?(Array) && !node.empty?

        if node[0].to_s == "store" && node.length >= 3 && node[2].is_a?(Sym)
          slots[node[2].name] = true if node[2].sigil == "$"
          globs[node[2].name] = true if node[2].sigil == "@"
        end
        node[1..].each { |child| walk.call(child) }
      end
      stmts.each { |s| walk.call(s) }
      [slots.keys, globs.keys]
    end

    def havoc_modified(st, mod_slots, mod_globals)
      mod_slots.each do |sname|
        next unless st.slots.key?(sname)

        ty = st.slots[sname][0]
        st.slots[sname] = [ty, fresh("havoc_#{sname}", ty)]
      end
      mod_globals.each do |gname|
        next unless st.globals_val.key?(gname)

        ty = st.globals_val[gname][0]
        st.globals_val[gname] = [ty, fresh("havoc_#{gname}", ty)]
      end
    end

    def check_ptr_alive(meta, op_name, st)
      if meta.base_id.start_with?("slot:")
        sname = meta.base_id.delete_prefix("slot:")
        unless st.slot_alive.key?(sname)
          add_ob("undefined behaviour: access to an object whose lifetime has ended",
                 "#{op_name} of `#{sname}`, whose lifetime has ended", SymExpr::SBoolVal.new(false), st)
        end
      elsif meta.base_id.start_with?("heap:")
        res = st.resources[meta.base_id]
        if res && !res.alive
          add_ob("undefined behaviour: access to freed storage",
                 "#{op_name} of `#{res.label}`, already freed", SymExpr::SBoolVal.new(false), st)
        end
      end
    end

    def do_store(ty, addr_op, val, val_meta, st)
      if addr_op.is_a?(Sym)
        if addr_op.sigil == "$"
          sname = addr_op.name
          st.slots[sname] = [ty, val]
          st.slot_init[sname] = true
          if val_meta
            st.addr_meta["slot:#{sname}"] = val_meta
          else
            st.addr_meta.delete("slot:#{sname}")
          end
          return
        elsif addr_op.sigil == "@"
          gname = addr_op.name
          if @guarded_by.key?(gname)
            lock_name = @guarded_by[gname]
            unless st.locks.include?(lock_name)
              add_ob("data race: unguarded access to shared data",
                     "`#{gname}` is guarded by `#{lock_name}`, but written without holding the lock",
                     SymExpr::SBoolVal.new(false), st)
            end
          end
          st.globals_val[gname] = [ty, val]
          forget_param_cells(st)
          return
        end
      end
      meta = resolve_addr_meta(addr_op, st)
      return forget_reachable(st) unless meta

      check_ptr_alive(meta, "write", st)
      forget_param_cells(st, except: meta.base_id) unless meta.base_id.start_with?("slot:")
      if (direct = direct_name(meta, ty, st))
        return do_store(ty, direct, val, val_meta, st)
      end

      if st.mem_arrays.key?(meta.base_id) && meta.offset
        elem_w, arr = st.mem_arrays[meta.base_id]
        idx = offset_to_index(meta.offset, meta.elem_size)
        v_adj = SymExpr.s_width(val) > elem_w ? SymExpr.s_trunc(val, elem_w) : SymExpr.s_sext(val, elem_w)
        st.mem_arrays[meta.base_id] = [elem_w, SymExpr::SArrayStore.new(arr, idx, v_adj)]
        return
      end
      key = cell_key(meta)
      return havoc_base(meta.base_id, st) unless key

      st.scalar_mem[key] = val
    end

    # The variable a pointer names, when it points at the start of a local or a global that is not an array and the
    # access has its width: a write or read through it is one of that variable.
    def direct_name(meta, ty, st)
      return nil unless meta.offset.is_a?(SymExpr::SBVVal) && meta.offset.value.zero?

      kind, name = meta.base_id.split(":", 2)
      return nil if !%w[slot global].include?(kind) || st.mem_arrays.key?(meta.base_id)

      if kind == "slot"
        declared = @cur_func.slots[name]&.ty
        return nil unless declared
        return nil unless declared.is_a?(Types::StructType) || Types.type_size(declared, @mod.layout) == Types.type_size(ty, @mod.layout)

        Sym.new("$", name)
      else
        Sym.new("@", name)
      end
    end

    # The cell of a scalar that is not a variable: its base, and the byte offset when that is not zero. nil when the
    # offset is not a number.
    def cell_key(meta)
      return meta.base_id if meta.offset.nil?
      return nil unless meta.offset.is_a?(SymExpr::SBVVal)

      meta.offset.value.zero? ? meta.base_id : "#{meta.base_id}+#{meta.offset.value}"
    end

    # A write through a parameter or a global may change what another parameter points to: they may alias.
    def forget_param_cells(st, except: nil)
      other = ->(k) { k.start_with?("param:") && k.split("+").first != except }
      st.scalar_mem.delete_if { |k, _| other.call(k) }
      st.mem_arrays.keys.select { |k| other.call(k) }.each { |k| havoc_base(k, st) }
      return unless except&.start_with?("param:")

      st.globals_val.each { |k, (ty, _)| st.globals_val[k] = [ty, fresh("alias_g_#{k}", ty)] }
    end

    # A write through a pointer of unknown origin: it may reach any global, any cell, and any local whose address was
    # taken.
    def forget_reachable(st)
      @address_taken.each_key { |base| havoc_base(base, st) }
      st.scalar_mem.clear
      st.mem_arrays.keys.reject { |k| k.start_with?("slot:") }.each { |k| havoc_base(k, st) }
      st.globals_val.each { |k, (ty, _)| st.globals_val[k] = [ty, fresh("unknown_g_#{k}", ty)] }
    end

    def offset_to_index(off, elem_size)
      return off if elem_size <= 1
      return SymExpr::SBVVal.new(off.value / elem_size, off.width) if off.is_a?(SymExpr::SBVVal)

      SymExpr::SBinOp.new("sdiv", off, SymExpr::SBVVal.new(elem_size, SymExpr.s_width(off)), SymExpr.s_width(off))
    end

    def resolve_addr_meta(op, st)
      if op.is_a?(Sym)
        return PtrMeta.new("slot:#{op.name}", SymExpr::SBVVal.new(0, @ptr_width), 1, nil, true) if op.sigil == "$"
        return PtrMeta.new("global:#{op.name}", SymExpr::SBVVal.new(0, @ptr_width)) if op.sigil == "@"
      end
      return st.addr_meta["reg:#{op}"] if op.is_a?(Atom) && st.addr_meta.key?("reg:#{op}")

      nil
    end

    def eval_op(op, st)
      if op.is_a?(Atom)
        name = op.to_s
        return [st.regs[name][1], st.addr_meta["reg:#{name}"]] if st.regs.key?(name)
        return [SymExpr::SBVVal.new(Integer(name, 0), 64), nil] if /\A-?\d+\z/.match?(name)

        return [SymExpr::SBVVal.new(0, 32), nil]
      end
      if op.is_a?(Sym)
        if op.sigil == "$"
          sname = op.name
          slot = @cur_func.slots[sname]
          cnt = slot && slot.ty.is_a?(Types::ArrayType) ? slot.ty.count : nil
          esz = slot && slot.ty.is_a?(Types::ArrayType) ? Types.type_size(slot.ty.element, @mod.layout) : 1
          @address_taken["slot:#{sname}"] = true
          bv = base_addr_bv("slot:#{sname}")
          st.path_cond << SymExpr::SBinOp.new("ne", bv, SymExpr::SBVVal.new(0, @ptr_width), 1)
          return [bv, PtrMeta.new("slot:#{sname}", SymExpr::SBVVal.new(0, @ptr_width), esz, cnt, true, false, true)]
        elsif op.sigil == "@"
          gname = op.name
          bv = base_addr_bv("global:#{gname}")
          st.path_cond << SymExpr::SBinOp.new("ne", bv, SymExpr::SBVVal.new(0, @ptr_width), 1)
          return [bv, PtrMeta.new("global:#{gname}", SymExpr::SBVVal.new(0, @ptr_width), 1, nil, false, false, true)]
        elsif op.sigil == "&"
          bv = base_addr_bv("fn:#{op.name}")
          st.path_cond << SymExpr::SBinOp.new("ne", bv, SymExpr::SBVVal.new(0, @ptr_width), 1)
          return [bv, nil]
        end
      end
      if op.is_a?(Array) && !op.empty?
        tag = op[0].to_s
        if tag == "const" && op.length >= 3
          ty = Types.parse_type(op[1], @mod.layout)
          val_tok = op[2].to_s
          return [SymExpr::SBoolVal.new(val_tok == "true" || val_tok == "1"), nil] if ty.is_a?(Types::BoolType)
          return [SymExpr::SBVVal.new(Integer(val_tok, 0), ty.width), nil] if ty.is_a?(Types::IntType)
          return [SymExpr::SFPVal.new(val_tok.to_f, ty.width), nil] if ty.is_a?(Types::FloatType)

          return [SymExpr::SBVVal.new(Integer(val_tok, 0), @ptr_width), nil]
        elsif tag == "null"
          return [SymExpr::SBVVal.new(0, @ptr_width), nil]
        end
      end
      [SymExpr::SBVVal.new(0, 32), nil]
    end

    def eval_rval(expr, ty, st)
      return eval_op(expr, st) unless expr.is_a?(Array) && !expr.empty?

      tag = expr[0].to_s
      if tag == "load" && expr.length >= 3
        lty = Types.parse_type(expr[1], @mod.layout)
        addr_op = expr[2]
        if addr_op.is_a?(Sym)
          if addr_op.sigil == "$"
            sname = addr_op.name
            if !st.slot_alive.key?(sname)
              add_ob("undefined behaviour: access to an object whose lifetime has ended",
                     "read of `#{sname}`, whose lifetime has ended", SymExpr::SBoolVal.new(false), st)
            elsif !st.slot_init.key?(sname) && @env.language.uninitialized_read_is_ub && !sname.start_with?("tmp")
              add_ob("undefined behaviour: reading an indeterminate value",
                     "read of uninitialized variable `#{sname}`", SymExpr::SBoolVal.new(false), st)
            end
            return [st.slots[sname][1], st.addr_meta["slot:#{sname}"]] if st.slots.key?(sname)

            val = fresh("uninit_#{sname}", lty)
            st.slots[sname] = [lty, val]
            return [val, nil]
          elsif addr_op.sigil == "@"
            gname = addr_op.name
            if @guarded_by.key?(gname)
              lock_name = @guarded_by[gname]
              unless st.locks.include?(lock_name)
                add_ob("data race: unguarded access to shared data",
                       "`#{gname}` is guarded by `#{lock_name}`, but read without holding the lock",
                       SymExpr::SBoolVal.new(false), st)
              end
            end
            return [st.globals_val[gname][1], nil] if st.globals_val.key?(gname)

            val = fresh("glob_#{gname}", lty)
            st.globals_val[gname] = [lty, val]
            return [val, nil]
          end
        end
        meta = resolve_addr_meta(addr_op, st)
        if meta
          check_ptr_alive(meta, "read", st)
          if (direct = direct_name(meta, lty, st))
            return eval_rval([expr[0], expr[1], direct], ty, st)
          end
          if st.mem_arrays.key?(meta.base_id) && meta.offset
            _, arr = st.mem_arrays[meta.base_id]
            idx = offset_to_index(meta.offset, meta.elem_size)
            return [SymExpr::SArraySelect.new(arr, idx), nil]
          end
          key = cell_key(meta)
          return [st.scalar_mem[key], nil] if key && st.scalar_mem.key?(key)
        end
        return [fresh("mem", lty), nil]
      end

      return eval_op(expr[2], st) if tag == "bitcast" && expr.length >= 3

      if tag == "offset" && expr.length >= 3
        base_v, base_m = eval_op(expr[1], st)
        off_n = expr[2].to_s.to_i
        res_v = SymExpr::SBinOp.new("add", base_v, SymExpr::SBVVal.new(off_n, @ptr_width), @ptr_width)
        if base_m
          new_off = if base_m.offset.nil?
                      SymExpr::SBVVal.new(off_n, @ptr_width)
                    elsif base_m.offset.is_a?(SymExpr::SBVVal)
                      SymExpr::SBVVal.new(base_m.offset.value + off_n, @ptr_width)
                    else
                      SymExpr::SBinOp.new("add", base_m.offset, SymExpr::SBVVal.new(off_n, @ptr_width), @ptr_width)
                    end
          return [res_v, PtrMeta.new(base_m.base_id, new_off, base_m.elem_size, base_m.array_count, base_m.is_local, base_m.is_heap, base_m.nonnull)]
        end
        return [res_v, nil]
      end

      if tag == "index" && expr.length >= 4
        base_v, base_m = eval_op(expr[1], st)
        idx_v, = eval_op(expr[2], st)
        esz = /\A\d+\z/.match?(expr[3].to_s) ? expr[3].to_s.to_i : 1
        idx_p = SymExpr.s_sext(idx_v, @ptr_width)
        byte_off = idx_p.is_a?(SymExpr::SBVVal) ? SymExpr::SBVVal.new(idx_p.value * esz, @ptr_width) : SymExpr::SBinOp.new("mul", idx_p, SymExpr::SBVVal.new(esz, @ptr_width), @ptr_width)
        res_v = SymExpr::SBinOp.new("add", base_v, byte_off, @ptr_width)
        if base_m
          new_off = if base_m.offset.nil?
                      byte_off
                    elsif base_m.offset.is_a?(SymExpr::SBVVal) && byte_off.is_a?(SymExpr::SBVVal)
                      SymExpr::SBVVal.new(base_m.offset.value + byte_off.value, @ptr_width)
                    else
                      SymExpr::SBinOp.new("add", base_m.offset, byte_off, @ptr_width)
                    end
          return [res_v, PtrMeta.new(base_m.base_id, new_off, esz, base_m.array_count, base_m.is_local, base_m.is_heap, base_m.nonnull)]
        end
        return [res_v, nil]
      end

      if %w[wadd nadd cadd wsub nsub csub wmul nmul cmul].include?(tag) && expr.length >= 4
        aty = Types.parse_type(expr[1], @mod.layout)
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        w = aty.is_a?(Types::IntType) ? aty.width : SymExpr.s_width(a)
        if %w[nadd cadd nsub csub nmul cmul].include?(tag) && aty.is_a?(Types::IntType) && aty.signed
          w2 = w * 2
          a_ext = SymExpr.s_sext(a, w2)
          b_ext = SymExpr.s_sext(b, w2)
          if tag.end_with?("add")
            exact = SymExpr::SBinOp.new("add", a_ext, b_ext, w2)
            op_name = "addition"
          elsif tag.end_with?("sub")
            exact = SymExpr::SBinOp.new("sub", a_ext, b_ext, w2)
            op_name = "subtraction"
          else
            exact = SymExpr::SBinOp.new("mul", a_ext, b_ext, w2)
            op_name = "multiplication"
          end
          cond = SymExpr.s_and(
            SymExpr::SBinOp.new("sge", exact, SymExpr::SBVVal.new(aty.min_value, w2), 1),
            SymExpr::SBinOp.new("sle", exact, SymExpr::SBVVal.new(aty.max_value, w2), 1)
          )
          add_ob("undefined behaviour: signed integer overflow", "overflow in signed integer #{op_name} (#{aty})", cond, st)
        end
        bop = tag.end_with?("add") ? "add" : (tag.end_with?("sub") ? "sub" : "mul")
        return [SymExpr::SBinOp.new(bop, a, b, w, aty.is_a?(Types::IntType) && aty.signed), nil]
      end

      if %w[wneg cneg].include?(tag) && expr.length >= 3
        aty = Types.parse_type(expr[1], @mod.layout)
        a, = eval_op(expr[2], st)
        if aty.is_a?(Types::IntType) && aty.signed && aty.width >= @env.target.int_width
          add_ob("undefined behaviour: signed integer overflow", "overflow in signed integer negation (#{aty})",
                 SymExpr::SBinOp.new("ne", a, SymExpr::SBVVal.new(aty.min_value, aty.width), 1), st)
        end
        return [SymExpr::SUnOp.new("neg", a, SymExpr.s_width(a)), nil]
      end

      if %w[cdiv crem udiv urem].include?(tag) && expr.length >= 4
        aty = Types.parse_type(expr[1], @mod.layout)
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        w = SymExpr.s_width(a)
        add_ob("undefined behaviour: division by zero", "divisor may be zero",
               SymExpr::SBinOp.new("ne", b, SymExpr::SBVVal.new(0, SymExpr.s_width(b)), 1), st)
        if aty.is_a?(Types::IntType) && aty.signed && %w[cdiv crem].include?(tag)
          not_min_neg1 = SymExpr.s_not(SymExpr.s_and(
            SymExpr::SBinOp.new("eq", a, SymExpr::SBVVal.new(aty.min_value, w), 1),
            SymExpr::SBinOp.new("eq", b, SymExpr::SBVVal.new(-1, SymExpr.s_width(b)), 1)
          ))
          add_ob("undefined behaviour: signed division overflow", "INT_MIN / -1 overflow", not_min_neg1, st)
          return [SymExpr::SBinOp.new(tag == "cdiv" ? "sdiv" : "srem", a, b, w), nil]
        end
        return [SymExpr::SBinOp.new(%w[udiv cdiv].include?(tag) ? "udiv" : "urem", a, b, w, false), nil]
      end

      if %w[cshl cshr shl shr].include?(tag) && expr.length >= 4
        aty = Types.parse_type(expr[1], @mod.layout)
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        w = SymExpr.s_width(a)
        b_fit = SymExpr.s_width(b) < w ? SymExpr.s_sext(b, w) : SymExpr.s_trunc(b, w)
        if %w[cshl cshr].include?(tag)
          add_ob("undefined behaviour: invalid shift amount", "shift count out of range [0, #{w - 1}]",
                 SymExpr.s_and(SymExpr::SBinOp.new("sge", b_fit, SymExpr::SBVVal.new(0, w), 1),
                               SymExpr::SBinOp.new("ult", b_fit, SymExpr::SBVVal.new(w, w), 1)), st)
        end
        if tag == "cshl" && aty.is_a?(Types::IntType) && aty.signed
          if @env.language.left_shift_of_negative_is_ub
            add_ob("undefined behaviour: left shift of negative value", "left operand of << is negative",
                   SymExpr::SBinOp.new("sge", a, SymExpr::SBVVal.new(0, w), 1), st)
          end
          if @env.language.left_shift_overflow_is_ub
            w2 = w * 2
            shifted = SymExpr::SBinOp.new("shl", SymExpr.s_sext(a, w2), SymExpr.s_zext(b_fit, w2), w2)
            add_ob("undefined behaviour: left shift overflow", "signed left shift overflows target type",
                   SymExpr.s_and(SymExpr::SBinOp.new("sge", shifted, SymExpr::SBVVal.new(aty.min_value, w2), 1),
                                 SymExpr::SBinOp.new("sle", shifted, SymExpr::SBVVal.new(aty.max_value, w2), 1)), st)
          end
        end
        return [SymExpr::SBinOp.new("shl", a, b_fit, w), nil] if %w[cshl shl].include?(tag)
        return [SymExpr::SBinOp.new("ashr", a, b_fit, w), nil] if aty.is_a?(Types::IntType) && aty.signed

        return [SymExpr::SBinOp.new("lshr", a, b_fit, w, false), nil]
      end

      if %w[and or xor].include?(tag) && expr.length >= 4
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        if SymExpr.s_is_bool(a)
          return [SymExpr.s_and(a, b), nil] if tag == "and"
          return [SymExpr.s_or(a, b), nil] if tag == "or"

          return [SymExpr::SBinOp.new("ne", a, b, 1), nil]
        end
        bop = { "and" => "band", "or" => "bor", "xor" => "bxor" }[tag]
        return [SymExpr::SBinOp.new(bop, a, b, SymExpr.s_width(a)), nil]
      end

      if tag == "not" && expr.length >= 3
        a, = eval_op(expr[2], st)
        return [SymExpr.s_is_bool(a) ? SymExpr.s_not(a) : SymExpr::SUnOp.new("bnot", a, SymExpr.s_width(a)), nil]
      end

      cmp_ops = {
        "eq" => "eq", "eq.s" => "eq", "eq.u" => "eq",
        "ne" => "ne", "ne.s" => "ne", "ne.u" => "ne",
        "lt.s" => "slt", "lt.u" => "ult",
        "le.s" => "sle", "le.u" => "ule",
        "gt.s" => "sgt", "gt.u" => "ugt",
        "ge.s" => "sge", "ge.u" => "uge"
      }
      if cmp_ops.key?(tag) && expr.length >= 4
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        return [SymExpr::SBinOp.new(cmp_ops[tag], a, b, 1), nil]
      end

      if %w[fadd fsub fmul fdiv].include?(tag) && expr.length >= 4
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        res = SymExpr::SBinOp.new(tag, a, b, SymExpr.s_width(a))
        if @check_nan
          add_ob("floating point: NaN", "floating point operation may produce NaN", SymExpr.s_not(SymExpr::SUnOp.new("fp_isnan", res, 1)), st)
          add_ob("floating point: infinity", "floating point operation may produce infinity", SymExpr.s_not(SymExpr::SUnOp.new("fp_isinf", res, 1)), st)
        end
        return [res, nil]
      end

      if tag == "fneg" && expr.length >= 3
        a, = eval_op(expr[2], st)
        return [SymExpr::SUnOp.new("fp_neg", a, SymExpr.s_width(a)), nil]
      end

      if %w[feq fne flt fle fgt fge].include?(tag) && expr.length >= 4
        a, = eval_op(expr[2], st)
        b, = eval_op(expr[3], st)
        return [SymExpr::SBinOp.new(tag, a, b, 1), nil]
      end

      if tag == "iconv" && expr.length >= 3
        dst_ty = Types.parse_type(expr[1], @mod.layout)
        a, = eval_op(expr[2], st)
        return [to_bool(a), nil] if dst_ty.is_a?(Types::BoolType)
        if dst_ty.is_a?(Types::IntType)
          return [SymExpr::SIte.new(a, SymExpr::SBVVal.new(1, dst_ty.width), SymExpr::SBVVal.new(0, dst_ty.width)), nil] if SymExpr.s_is_bool(a)

          cur_w = SymExpr.s_width(a)
          return [a, nil] if cur_w == dst_ty.width
          return [dst_ty.signed ? SymExpr.s_sext(a, dst_ty.width) : SymExpr.s_zext(a, dst_ty.width), nil] if cur_w < dst_ty.width

          return [SymExpr.s_trunc(a, dst_ty.width), nil]
        end
        return [a, nil]
      end

      return exec_call(expr, ty, st) if %w[call icall].include?(tag)

      [fresh("expr", ty), nil]
    end

    def exec_call(expr, ret_ty, st)
      return [fresh("icall", ret_ty), nil] if expr.length < 3 || !expr[2].is_a?(Sym) || expr[2].sigil != "&"

      callee = expr[2].name
      arg_vals = expr[3..].map { |a| eval_op(a, st) }

      # Preserve pointer provenance through std::move (modeled after proof_cpp 25-move/after_move).
      if callee.start_with?("_ZSt4move") && !arg_vals.empty? && arg_vals[0][1]
        return [arg_vals[0][0], arg_vals[0][1].dup]
      end

      # Check / clear moved-from state on `this` (arg0).
      if !arg_vals.empty? && arg_vals[0][1] && st.moved_from.key?(arg_vals[0][1].base_id)
        bid = arg_vals[0][1].base_id
        if /D[012]Ev\z/.match?(callee) || /aSE|5clear|5reset|6assign/.match?(callee)
          st.moved_from.delete(bid)
        else
          label = bid.delete_prefix("slot:")
          add_ob("use after move", "object `#{label}` used after std::move", SymExpr::SBoolVal.new(false), st)
        end
      end

      # Move constructor / move assignment marks source (arg1) as moved-from.
      if (/C[12]EOS/.match?(callee) || /aSEOS/.match?(callee)) && arg_vals.length >= 2 && arg_vals[1][1]
        src_bid = arg_vals[1][1].base_id
        if st.moved_from.key?(src_bid)
          label = src_bid.delete_prefix("slot:")
          add_ob("use after move", "object `#{label}` moved again after std::move", SymExpr::SBoolVal.new(false), st)
        end
        st.moved_from[src_bid] = true
        st.moved_from.delete(arg_vals[0][1].base_id) if arg_vals[0][1]
      end

      # In-body proof_assert / proof_assume (modeled after proof_cpp 23-assert).
      if callee == "__proof_assert" && !arg_vals.empty?
        aval = arg_vals[0][0]
        cond = SymExpr.s_is_bool(aval) ? aval : SymExpr.s_not(SymExpr::SBinOp.new("eq", aval, SymExpr::SBVVal.new(0, SymExpr.s_width(aval)), 1))
        add_ob("assertion", "proof_assert holds at this program point", cond, st, "", prefer_int: true)
        return [SymExpr::SBVVal.new(0, 32), nil]
      end
      if callee == "__proof_assume" && !arg_vals.empty?
        aval = arg_vals[0][0]
        cond = SymExpr.s_is_bool(aval) ? aval : SymExpr.s_not(SymExpr::SBinOp.new("eq", aval, SymExpr::SBVVal.new(0, SymExpr.s_width(aval)), 1))
        st.path_cond << cond
        return [SymExpr::SBVVal.new(0, 32), nil]
      end

      # C standard memcpy overlap UB check (modeled after proof_cpp 18-cmemory/memcpy).
      if %w[memcpy __builtin_memcpy].include?(callee) && arg_vals.length >= 3
        dst_val, dst_meta = arg_vals[0]
        src_val, src_meta = arg_vals[1]
        n_val, = arg_vals[2]
        n128 = SymExpr.s_zext(n_val, SPEC_BV_WIDTH)
        zero128 = SymExpr::SBVVal.new(0, SPEC_BV_WIDTH)
        if dst_meta && src_meta && dst_meta.base_id == src_meta.base_id
          d_off = SymExpr.s_sext(dst_meta.offset, SPEC_BV_WIDTH)
          s_off = SymExpr.s_sext(src_meta.offset, SPEC_BV_WIDTH)
          disjoint = SymExpr.s_or(
            SymExpr::SBinOp.new("eq", n128, zero128, 1),
            SymExpr::SBinOp.new("sle", SymExpr::SBinOp.new("add", d_off, n128, SPEC_BV_WIDTH), s_off, 1),
            SymExpr::SBinOp.new("sle", SymExpr::SBinOp.new("add", s_off, n128, SPEC_BV_WIDTH), d_off, 1)
          )
          add_ob("undefined behaviour: overlapping memcpy",
                 "memcpy source and destination ranges must not overlap",
                 disjoint, st, "", prefer_int: true)
        elsif dst_meta && src_meta &&
              (dst_meta.base_id.start_with?("slot:", "heap:") && src_meta.base_id.start_with?("slot:", "heap:"))
          # Distinct local or heap objects are guaranteed non-overlapping.
        else
          d128 = SymExpr.s_zext(dst_val, SPEC_BV_WIDTH)
          s128 = SymExpr.s_zext(src_val, SPEC_BV_WIDTH)
          disjoint = SymExpr.s_or(
            SymExpr::SBinOp.new("eq", n128, zero128, 1),
            SymExpr::SBinOp.new("sle", SymExpr::SBinOp.new("add", d128, n128, SPEC_BV_WIDTH), s128, 1),
            SymExpr::SBinOp.new("sle", SymExpr::SBinOp.new("add", s128, n128, SPEC_BV_WIDTH), d128, 1)
          )
          add_ob("undefined behaviour: overlapping memcpy",
                 "memcpy source and destination ranges must not overlap",
                 disjoint, st, "", prefer_int: true)
        end
      end

      if callee == @cur_func.name && !@entry_decreases.empty?
        callee_state = State.new
        callee_state.path_cond = st.path_cond.dup
        @cur_func.params.each_with_index do |p, idx|
          callee_state.regs[p.reg] = [p.ty, arg_vals[idx][0]] if idx < arg_vals.length
        end
        @entry_decreases.each do |dcl, entry_m|
          call_m = eval_spec_int(dcl.expr, callee_state, @cur_func)
          add_ob("termination (recursion lower bound)", "measure `#{dcl.source}` >= 0",
                 SymExpr::SBinOp.new("sge", call_m, SymExpr::SBVVal.new(0, SPEC_BV_WIDTH), 1), st, "", prefer_int: true)
          add_ob("termination (recursion decreases)", "measure `#{dcl.source}` decreases on recursive call",
                 SymExpr::SBinOp.new("slt", call_m, entry_m, 1), st, "", prefer_int: true)
        end
      end

      spec, std_entry = find_spec(callee)
      @used_stdlib << std_entry.name if std_entry && !@used_stdlib.include?(std_entry.name)

      res_val = fresh("call_res", ret_ty)
      res_meta = nil

      unless spec
        dm = IRParse.demangle(callee)
        @unverified_externs << dm if !@mod.functions.key?(callee) && !@unverified_externs.include?(dm)
        arg_vals.each { |_, am| havoc_base(am.base_id, st) if am }
        return [res_val, nil]
      end

      if !@mod.functions.key?(callee) && std_entry.nil?
        dm = IRParse.demangle(callee)
        @trusted_externs << dm unless @trusted_externs.include?(dm)
      end

      if @cur_noexcept
        spec.of_kind("throws").each do |cl|
          tcond = eval_spec_bool(cl.expr, st, @cur_func, call_args: arg_vals, callee_spec: spec)
          add_ob("exception: escapes noexcept function",
                 "`#{spec.name}` throws when `#{cl.source}`, which is not ruled out",
                 SymExpr.s_not(tcond), st)
        end
      end

      spec.of_kind("requires").each do |cl|
        rcond = eval_spec_bool(cl.expr, st, @cur_func, call_args: arg_vals, callee_spec: spec)
        add_ob("precondition of the callee", "`#{spec.name}` requires `#{cl.source}` to hold before the call", rcond, st)
      end

      spec.of_kind("acquires").each do |cl|
        lk_name = resolve_lock_name(cl.expr, arg_vals)
        if st.locks.include?(lk_name)
          add_ob("double lock acquisition", "lock `#{lk_name}` is already held", SymExpr::SBoolVal.new(false), st)
        else
          st.locks.each { |prev| st.lock_order_edges << [prev, lk_name] }
          st.locks << lk_name
          spec.of_kind("owns").each do
            st.owns[arg_vals[0][1].base_id] = ["lock", lk_name] if !arg_vals.empty? && arg_vals[0][1]
          end
        end
      end

      if spec.of_kind("acquires").empty? && !spec.of_kind("owns").empty?
        spec.of_kind("owns").each do |ocl|
          target_id = resolve_arg_base(ocl.expr, arg_vals, callee_spec: spec)
          st.owns[arg_vals[0][1].base_id] = ["heap", target_id] if target_id && !arg_vals.empty? && arg_vals[0][1]
        end
      end

      spec.of_kind("releases").each do |cl|
        lk_name = resolve_release_name(cl.expr, arg_vals, st)
        if st.locks.include?(lk_name)
          st.locks.delete(lk_name)
        else
          add_ob("stray lock release", "lock `#{lk_name}` is not held when released", SymExpr::SBoolVal.new(false), st)
        end
      end

      spec.of_kind("allocates").each do |cl|
        @fresh_counter += 1
        hid = "heap:#{@fresh_counter}"
        label = std_entry && !std_entry.result_label.empty? ? std_entry.result_label : "return value of #{spec.name}()"
        st.resources[hid] = ResourceInfo.new(label, cl.qualifier, true, st.loc)
        res_meta = PtrMeta.new(hid, SymExpr::SBVVal.new(0, @ptr_width), 1, nil, false, true, true)
        st.path_cond << SymExpr::SBinOp.new("ne", res_val, SymExpr::SBVVal.new(0, @ptr_width), 1)
      end

      spec.of_kind("frees").each do |cl|
        target_id = resolve_free_target(cl.expr, arg_vals, st)
        if target_id.nil? || !st.resources.key?(target_id)
          add_ob("double free or invalid free", "releasing storage not currently held", SymExpr::SBoolVal.new(false), st)
        else
          res = st.resources[target_id]
          if !res.alive
            add_ob("double free", "storage `#{res.label}` has already been freed", SymExpr::SBoolVal.new(false), st)
          elsif !cl.qualifier.empty? && !res.qualifier.empty? && cl.qualifier != res.qualifier
            add_ob("mismatched deallocation", "#{res.qualifier} storage freed with #{cl.qualifier}", SymExpr::SBoolVal.new(false), st)
          else
            res.alive = false
          end
        end
      end

      spec.of_kind("sets").each do |cl|
        st.engaged[arg_vals[0][1].base_id] = SymExpr::SBoolVal.new(true) if cl.expr.is_a?(Spec::Ref) && cl.expr.name == "engaged" && !arg_vals.empty? && arg_vals[0][1]
      end
      spec.of_kind("clears").each do |cl|
        st.engaged[arg_vals[0][1].base_id] = SymExpr::SBoolVal.new(false) if cl.expr.is_a?(Spec::Ref) && cl.expr.name == "engaged" && !arg_vals.empty? && arg_vals[0][1]
      end
      spec.of_kind("returns").each do |cl|
        if cl.expr.is_a?(Spec::Ref) && cl.expr.name == "engaged" && !arg_vals.empty? && arg_vals[0][1]
          eng = st.engaged[arg_vals[0][1].base_id]
          st.path_cond << SymExpr::SBinOp.new("eq", res_val, eng, 1) if eng && SymExpr.s_is_bool(res_val)
        end
      end
      spec.of_kind("counts").each do |cl|
        if cl.expr.is_a?(Spec::Ref) && cl.expr.name == "size" && !arg_vals.empty? && arg_vals[0][1]
          bid = arg_vals[0][1].base_id
          st.sizes[bid] ||= fresh_bv("size_#{bid}", 64, signed: false)
          st.path_cond << SymExpr::SBinOp.new("eq", SymExpr.s_zext(res_val, 64), st.sizes[bid], 1)
        end
      end

      spec.of_kind("derives").each do |cl|
        bid = resolve_arg_base(cl.expr, arg_vals, callee_spec: spec)
        next unless bid

        gen = st.generations.fetch(bid, 0)
        st.path_cond << SymExpr::SBinOp.new("ne", res_val, SymExpr::SBVVal.new(0, @ptr_width), 1) if ret_ty.is_a?(Types::PtrType)
        res_meta = PtrMeta.new("derived:#{bid}", SymExpr::SBVVal.new(0, @ptr_width), 1, nil, false, false, true, [bid, gen])
      end

      if std_entry && ret_ty.is_a?(Types::PtrType) && res_meta.nil?
        st.path_cond << SymExpr::SBinOp.new("ne", res_val, SymExpr::SBVVal.new(0, @ptr_width), 1)
        res_meta = PtrMeta.new("stdlib:ref", SymExpr::SBVVal.new(0, @ptr_width), 1, nil, false, false, true)
      end

      spec.of_kind("invalidates").each do |cl|
        bid = resolve_arg_base(cl.expr, arg_vals, callee_spec: spec)
        st.generations[bid] = st.generations.fetch(bid, 0) + 1 if bid
      end

      mod_clauses = spec.of_kind("modifies")
      if !mod_clauses.empty?
        mod_clauses.each { |mcl| apply_modifies(mcl.expr, arg_vals, st, callee_spec: spec) }
      elsif %w[acquires releases frees allocates returns counts sets clears].none? { |k| !spec.of_kind(k).empty? }
        arg_vals.each { |_, am| havoc_base(am.base_id, st) if am }
      end

      spec.of_kind("ensures").each do |cl|
        st.path_cond << eval_spec_bool(cl.expr, st, @cur_func, result_val: res_val, result_name: cl.result_name, call_args: arg_vals, callee_spec: spec)
      end

      [res_val, res_meta]
    end

    def havoc_base(base_id, st)
      if base_id.start_with?("slot:")
        sname = base_id.delete_prefix("slot:")
        if st.slots.key?(sname)
          ty = st.slots[sname][0]
          st.slots[sname] = [ty, fresh("mod_#{sname}", ty)]
        end
      end
      if st.mem_arrays.key?(base_id)
        elem_w, = st.mem_arrays[base_id]
        @fresh_counter += 1
        st.mem_arrays[base_id] = [elem_w, SymExpr::SArrayVar.new("mod_arr_#{@fresh_counter}", elem_w)]
      end
      st.scalar_mem[base_id] = fresh_bv("mod_mem", SymExpr.s_width(st.scalar_mem[base_id])) if st.scalar_mem.key?(base_id)
      st.scalar_mem.delete_if { |k, _| k.start_with?("#{base_id}+") }
      return unless base_id.start_with?("global:")

      name = base_id.delete_prefix("global:")
      return unless st.globals_val.key?(name)

      ty = st.globals_val[name][0]
      st.globals_val[name] = [ty, fresh("mod_g_#{name}", ty)]
    end

    def apply_modifies(expr, arg_vals, st, callee_spec: nil)
      if expr.is_a?(Spec::Range)
        bid = resolve_arg_base(expr.base, arg_vals, callee_spec: callee_spec)
        if bid && st.mem_arrays.key?(bid)
          elem_w, old_arr = st.mem_arrays[bid]
          lo = SymExpr.s_trunc(eval_spec_int(expr.low, st, @cur_func, call_args: arg_vals, callee_spec: callee_spec), @ptr_width)
          hi = SymExpr.s_trunc(eval_spec_int(expr.high, st, @cur_func, call_args: arg_vals, callee_spec: callee_spec), @ptr_width)
          @fresh_counter += 1
          fresh_arr = SymExpr::SArrayVar.new("mod_rng_#{@fresh_counter}", elem_w)
          st.mem_arrays[bid] = [elem_w, SymExpr::SArrayRangeHavoc.new(old_arr, fresh_arr, lo, hi)]
        end
        return
      end
      bid = resolve_arg_base(expr, arg_vals, callee_spec: callee_spec)
      havoc_base(bid, st) if bid
    end

    def resolve_arg_base(expr, arg_vals, callee_spec: nil)
      return nil unless expr.is_a?(Spec::Ref)

      name = expr.name
      return (!arg_vals.empty? && arg_vals[0][1] ? arg_vals[0][1].base_id : nil) if name == "this"
      if /\Aarg(\d+)\z/.match?(name)
        idx = name[3..].to_i
        return idx < arg_vals.length && arg_vals[idx][1] ? arg_vals[idx][1].base_id : nil
      end
      if callee_spec && callee_spec.param_names.include?(name)
        idx = callee_spec.param_names.index(name)
        return idx < arg_vals.length && arg_vals[idx][1] ? arg_vals[idx][1].base_id : nil
      end
      !arg_vals.empty? && arg_vals[0][1] ? arg_vals[0][1].base_id : nil
    end

    def resolve_lock_name(expr, arg_vals)
      return "lock" unless expr.is_a?(Spec::Ref)

      if expr.name == "this" && !arg_vals.empty? && arg_vals[0][1]
        return arg_vals[0][1].base_id.delete_prefix("global:").delete_prefix("slot:").delete_prefix("param:")
      end
      if /\Aarg(\d+)\z/.match?(expr.name)
        idx = expr.name[3..].to_i
        if idx < arg_vals.length && arg_vals[idx][1]
          return arg_vals[idx][1].base_id.delete_prefix("global:").delete_prefix("slot:").delete_prefix("param:")
        end
      end
      expr.name
    end

    def resolve_release_name(expr, arg_vals, st)
      if expr.is_a?(Spec::Ref) && expr.name == "owned" && !arg_vals.empty? && arg_vals[0][1] && st.owns.key?(arg_vals[0][1].base_id)
        return st.owns[arg_vals[0][1].base_id][1]
      end
      resolve_lock_name(expr, arg_vals)
    end

    def resolve_free_target(expr, arg_vals, st)
      if expr.is_a?(Spec::Ref) && expr.name == "owned" && !arg_vals.empty? && arg_vals[0][1] && st.owns.key?(arg_vals[0][1].base_id)
        return st.owns[arg_vals[0][1].base_id][1]
      end
      resolve_arg_base(expr, arg_vals)
    end

    def to_bool(val)
      SymExpr.s_is_bool(val) ? val : SymExpr::SBinOp.new("ne", val, SymExpr::SBVVal.new(0, SymExpr.s_width(val)), 1)
    end

    def to_spec_bv(val)
      return SymExpr::SIte.new(val, SymExpr::SBVVal.new(1, SPEC_BV_WIDTH), SymExpr::SBVVal.new(0, SPEC_BV_WIDTH)) if SymExpr.s_is_bool(val)

      SymExpr.s_width(val) < SPEC_BV_WIDTH ? SymExpr.s_sext(val, SPEC_BV_WIDTH) : val
    end

    def eval_spec_bool(expr, st, func, result_val: nil, result_name: nil, call_args: nil, env_bind: nil, callee_spec: nil)
      to_bool(eval_spec(expr, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: env_bind, callee_spec: callee_spec))
    end

    def eval_spec_int(expr, st, func, result_val: nil, result_name: nil, call_args: nil, env_bind: nil, callee_spec: nil)
      to_spec_bv(eval_spec(expr, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: env_bind, callee_spec: callee_spec))
    end

    def eval_spec(expr, st, func, result_val: nil, result_name: nil, call_args: nil, env_bind: nil, callee_spec: nil)
      bind = env_bind || {}
      return SymExpr::SBVVal.new(expr.value, SPEC_BV_WIDTH) if expr.is_a?(Spec::Num)
      return SymExpr::SFPVal.new(expr.value, 64) if expr.is_a?(Spec::Real)

      if expr.is_a?(Spec::Ref)
        name = expr.name
        return bind[name] if bind.key?(name)
        return SymExpr::SBoolVal.new(true) if name == "true"
        return SymExpr::SBoolVal.new(false) if name == "false"
        return SymExpr::SBVVal.new(0, @ptr_width) if name == "nullptr"
        return result_val if (name == "result" || (result_name && name == result_name)) && result_val

        if call_args
          return call_args[0][0] if name == "this" && !call_args.empty?
          if /\Aarg(\d+)\z/.match?(name)
            idx = name[3..].to_i
            if idx < call_args.length
              av = call_args[idx][0]
              return SymExpr.s_width(av) == 64 ? SymExpr.s_zext(av, SPEC_BV_WIDTH) : av
            end
          end
          if callee_spec && callee_spec.param_names.include?(name)
            idx = callee_spec.param_names.index(name)
            return call_args[idx][0] if idx < call_args.length
          end
        end
        consts = @env.constants
        return SymExpr::SBVVal.new(consts[name], SPEC_BV_WIDTH) if consts.key?(name)

        func.params.each { |p| return st.regs[p.reg][1] if p.name == name && st.regs.key?(p.reg) }
        return st.slots[name][1] if st.slots.key?(name)
        return st.globals_val[name][1] if st.globals_val.key?(name)

        return SymExpr::SVar.new("spec_#{name}", "int", SPEC_BV_WIDTH)
      end

      if expr.is_a?(Spec::Unary)
        v = eval_spec(expr.operand, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        case expr.op
        when "-"
          return SymExpr.s_is_fp(v) ? SymExpr::SUnOp.new("fp_neg", v, SymExpr.s_width(v)) : SymExpr::SUnOp.new("neg", to_spec_bv(v), SPEC_BV_WIDTH)
        when "+" then return v
        when "¬" then return SymExpr.s_not(to_bool(v))
        when "*"
          if expr.operand.is_a?(Spec::Ref)
            pname = expr.operand.name
            if call_args
              idx = 0
              if /\Aarg(\d+)\z/.match?(pname)
                idx = pname[3..].to_i
              elsif callee_spec && callee_spec.param_names.include?(pname)
                idx = callee_spec.param_names.index(pname)
              elsif @cur_spec && @cur_spec.param_names.include?(pname)
                idx = @cur_spec.param_names.index(pname)
              end
              if idx < call_args.length && call_args[idx][1]
                bid = call_args[idx][1].base_id
                if bid.start_with?("slot:")
                  sname = bid.delete_prefix("slot:")
                  return st.slots[sname][1] if st.slots.key?(sname)
                end
                st.scalar_mem[bid] ||= fresh_bv("deref_#{bid}", 32)
                return st.scalar_mem[bid]
              end
            end
            func.params.each do |p|
              next unless p.name == pname

              bid = "param:#{pname}"
              unless st.scalar_mem.key?(bid)
                pt_ty = p.ty.is_a?(Types::PtrType) ? p.ty.pointee : Types::IntType.new(true, 32)
                st.scalar_mem[bid] = fresh("deref_#{pname}", pt_ty)
              end
              return st.scalar_mem[bid]
            end
          end
          return fresh_bv("deref", SPEC_BV_WIDTH)
        end
      end

      if expr.is_a?(Spec::Binary)
        case expr.op
        when "×"
          return SymExpr.s_and(
            eval_spec_bool(expr.lhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec),
            eval_spec_bool(expr.rhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
          )
        when "∨"
          return SymExpr.s_or(
            eval_spec_bool(expr.lhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec),
            eval_spec_bool(expr.rhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
          )
        when "→"
          return SymExpr.s_implies(
            eval_spec_bool(expr.lhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec),
            eval_spec_bool(expr.rhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
          )
        end
        lv = eval_spec(expr.lhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        rv = eval_spec(expr.rhs, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        if SymExpr.s_is_fp(lv) || SymExpr.s_is_fp(rv)
          fop_map = { "≡" => "feq", "≢" => "fne", "<" => "flt", "≤" => "fle", ">" => "fgt", "≥" => "fge" }
          return SymExpr::SBinOp.new(fop_map[expr.op], lv, rv, 1) if fop_map.key?(expr.op)
        end
        if SymExpr.s_width(lv) == SymExpr.s_width(rv) && !SymExpr.s_is_bool(lv) && %w[≡ ≢].include?(expr.op)
          return SymExpr::SBinOp.new(expr.op == "≡" ? "eq" : "ne", lv, rv, 1)
        end
        lb = to_spec_bv(lv)
        rb = to_spec_bv(rv)
        cmp_map = { "≡" => "eq", "≢" => "ne", "<" => "slt", "≤" => "sle", ">" => "sgt", "≥" => "sge" }
        return SymExpr::SBinOp.new(cmp_map[expr.op], lb, rb, 1) if cmp_map.key?(expr.op)

        arith_map = { "+" => "add", "-" => "sub", "*" => "mul", "/" => "sdiv", "%" => "srem", "<<" => "shl", ">>" => "ashr" }
        return SymExpr::SBinOp.new(arith_map[expr.op], lb, rb, SPEC_BV_WIDTH) if arith_map.key?(expr.op)
      end

      if expr.is_a?(Spec::Cond)
        c = eval_spec_bool(expr.cond, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        t = eval_spec(expr.then_e, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        e = eval_spec(expr.otherwise, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        return SymExpr::SIte.new(c, t, e) if SymExpr.s_is_bool(t) && SymExpr.s_is_bool(e)

        return SymExpr::SIte.new(c, to_spec_bv(t), to_spec_bv(e))
      end

      if expr.is_a?(Spec::Let)
        v = eval_spec(expr.value, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec)
        nb = bind.dup
        nb[expr.name] = v
        return eval_spec(expr.body, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: nb, callee_spec: callee_spec)
      end

      if expr.is_a?(Spec::Index)
        idx = SymExpr.s_trunc(eval_spec_int(expr.index, st, func, result_val: result_name ? result_val : result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec), @ptr_width)
        if expr.base.is_a?(Spec::Ref)
          bname = expr.base.name
          bid = st.mem_arrays.key?("slot:#{bname}") ? "slot:#{bname}" : "param:#{bname}"
          return SymExpr::SArraySelect.new(st.mem_arrays[bid][1], idx) if st.mem_arrays.key?(bid)
        end
        return fresh_bv("idx", SPEC_BV_WIDTH)
      end

      if expr.is_a?(Spec::Call)
        args = expr.args.map { |a| eval_spec(a, st, func, result_val: result_val, result_name: result_name, call_args: call_args, env_bind: bind, callee_spec: callee_spec) }
        case expr.name
        when "abs"
          if args.length == 1
            x = to_spec_bv(args[0])
            return SymExpr::SIte.new(SymExpr::SBinOp.new("slt", x, SymExpr::SBVVal.new(0, SPEC_BV_WIDTH), 1), SymExpr::SUnOp.new("neg", x, SPEC_BV_WIDTH), x)
          end
        when "min"
          if args.length == 2
            a = to_spec_bv(args[0])
            b = to_spec_bv(args[1])
            return SymExpr::SIte.new(SymExpr::SBinOp.new("sle", a, b, 1), a, b)
          end
        when "max"
          if args.length == 2
            a = to_spec_bv(args[0])
            b = to_spec_bv(args[1])
            return SymExpr::SIte.new(SymExpr::SBinOp.new("sge", a, b, 1), a, b)
          end
        when "cond"
          if args.length == 3
            c = to_bool(args[0])
            return SymExpr::SIte.new(c, args[1], args[2]) if SymExpr.s_is_bool(args[1]) && SymExpr.s_is_bool(args[2])

            return SymExpr::SIte.new(c, to_spec_bv(args[1]), to_spec_bv(args[2]))
          end
        when "isnan" then return SymExpr::SUnOp.new("fp_isnan", args[0], 1) if args.length == 1
        when "isinf" then return SymExpr::SUnOp.new("fp_isinf", args[0], 1) if args.length == 1
        when "isfinite" then return SymExpr::SUnOp.new("fp_isfinite", args[0], 1) if args.length == 1
        when "engaged"
          if expr.args.length == 1
            bid = resolve_arg_base(expr.args[0], call_args || [])
            return st.engaged[bid] if bid && st.engaged.key?(bid)
            return st.engaged["param:#{expr.args[0].name}"] if expr.args[0].is_a?(Spec::Ref) && st.engaged.key?("param:#{expr.args[0].name}")
          end
        when "size"
          if expr.args.length == 1
            bid = resolve_arg_base(expr.args[0], call_args || [])
            return SymExpr.s_zext(st.sizes[bid], SPEC_BV_WIDTH) if bid && st.sizes.key?(bid)
            return SymExpr.s_zext(st.sizes["param:#{expr.args[0].name}"], SPEC_BV_WIDTH) if expr.args[0].is_a?(Spec::Ref) && st.sizes.key?("param:#{expr.args[0].name}")
          end
        end
      end

      SymExpr::SBoolVal.new(true)
    end
  end
end
