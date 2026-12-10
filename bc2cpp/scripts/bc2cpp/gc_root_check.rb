#!/usr/bin/env ruby
# frozen_string_literal: true

# GC_KEEP_OVERWRITTEN (bc2cpp.rb's prelude): a compiled register is a C local, which the collector does not scan,
# where the interpreter's register is a VM stack slot it does. So a value read out of a slot and still held by a
# register must be rooted when the store replaces it, or the next GC step in the same method frees it:
#   r = @list; @list = []; ...GC...; r         (Interpreter#take_move_route_requests, whose caller iterated it)
# The check generates a fixture whose methods read a value, overwrite or empty its slot, force a full GC and
# allocate (so a freed cell is reused), then use the value (built in the constructor, so no arena entry
# of the method itself keeps them alive); it runs each method interpreted and compiled, one
# process per method, and compares. It then builds the same fixture with BC2CPP_GC_KEEP_OVERWRITTEN=0 and demands
# that every method diverges, so the check cannot pass for a build that roots nothing and each root is needed.
# Needs MRBC and a full-core libmruby (BC2CPP_MRUBY_FULL / BC2CPP_FULL_BUILD_DIR, or rake and a C++ compiler).
ENV['BC2CPP_SIG_DIRS'] = ''

require 'tmpdir'
require_relative 'check_support'
require_relative 'fixture_runtime'
require_relative '../../tools/bc2cpp/keep_summary'
require_relative '../../tools/bc2cpp/keep_fuse'

suite = FixtureCheck.new('gc_root_check')
suite.require_mrbc!

# The call-name scan decides which callees may unlink a live element. Match the original NAME rule at identifier
# boundaries, through every ASCII whitespace byte, and next to arbitrary bytes in the binary generated text.
prefixes = ['', '1', '$', 'prefix', '_', '::', '.', '->', "\xff".b, '日本語'.b]
names = ['callee', '_callee', 'callee$part', 'callee2', '1callee', '$callee', 'a' * 512]
spaces = ['', ' ', "\t", "\n", "\r", "\v", "\f", " \t\n", "\0", "\xa0".b]
call_scans = prefixes.product(names, spaces).map { |prefix, name, space| "#{prefix}#{name}#{space}(nested());".b }
call_scans.concat(['(', '()()', 'outer(inner(a), b)', 'x ( y ( z (', 'f/* gap */(', 'f $ ('].map(&:b))
call_scans.each do |body|
  actual = []
  KeepSummary.each_call_name(body) { |name| actual << name }
  raise "call-name scan differs for #{body.inspect}" unless actual == body.scan(KeepSummary::NAME).flatten
end
suite.check("the call-name scanner preserves #{call_scans.size} lexical cases", true)

# KEEP_FUSE: a read rooted right after it calls its `_kept` form; anything but an immediate load into another register
# between them, a read the unit has no `_kept` form for, or a guarded read whose other arm is a register stays apart.
fuse_defs = "static inline mrb_value bc2cpp_getidx_kept(mrb_state* M, mrb_value recv, mrb_value key) {\n" \
            "static inline mrb_value bc2cpp_ary_entry_kept(mrb_state* M, mrb_value ary, mrb_int n) {\n"
fuse = lambda do |body|
  KeepFuse.apply("#{fuse_defs}#{body}").delete_prefix(fuse_defs)
end
suite.check('a rooted read calls its _kept form, across immediate loads into other registers (KEEP_FUSE)',
            fuse.call("  r5 = bc2cpp_getidx(M, r5, r6);\n  bc2cpp_keep(M, r5);\n") ==
              "  r5 = bc2cpp_getidx_kept(M, r5, r6);\n" &&
            fuse.call("r9 = bc2cpp_ary_entry(M, r4, bc2cpp_i);\nr10 = mrb_fixnum_value(bc2cpp_i);\nbc2cpp_keep(M, r9);\n") ==
              "r9 = bc2cpp_ary_entry_kept(M, r4, bc2cpp_i);\nr10 = mrb_fixnum_value(bc2cpp_i);\n" &&
            fuse.call("  r6 = mrb_array_p(r5) ? bc2cpp_ary_entry(M, r5, 1) : (1 == 0 ? r5 : mrb_nil_value());\n" \
                      "  bc2cpp_keep(M, r6);\n") ==
              "  r6 = mrb_array_p(r5) ? bc2cpp_ary_entry_kept(M, r5, 1) : (1 == 0 ? r5 : mrb_nil_value());\n")
kept_apart = [
  "  r5 = bc2cpp_getidx(M, r5, r6);\n  r7 = f(M, r5);\n  bc2cpp_keep(M, r5);\n",
  "  r5 = bc2cpp_getidx(M, r5, r6);\n  r5 = mrb_nil_value();\n  bc2cpp_keep(M, r5);\n",
  "  r5 = bc2cpp_getidx(M, r5, r6);\nL_3:;\n  bc2cpp_keep(M, r5);\n",
  "  r5 = bc2cpp_getidx(M, r5, r6);\n  bc2cpp_keep(M, r6);\n",
  "  r5 = bc2cpp_getidx0(M, r5);\n  bc2cpp_keep(M, r5);\n",
  "  r5 = bc2cpp_getidx(M, r5, r6) ? r1 : (r2);\n  bc2cpp_keep(M, r5);\n",
  "  r6 = mrb_array_p(r5) ? bc2cpp_ary_entry(M, r5, 0) : (0 == 0 ? r5 : mrb_nil_value());\n  bc2cpp_keep(M, r6);\n"
]
suite.check('a call, a write of the read register, a label, another register, an undefined form and a register arm ' \
            'keep the root apart', kept_apart.all? { |body| fuse.call(body) == body })

# LOOP_ARENA: a numeric op's scoped temporary, a yield's argument buffer and an Array literal's elements do not refuse
# the method's loops; any other mrb_value local does.
require_relative '../../tools/bc2cpp/loop_arena'
scoped = "{ mrb_value bc2cpp_nt;\nif (!mrb_undef_p(bc2cpp_nt = bc2cpp_num_add_float(M, r3, r4))) {\n  r3 = bc2cpp_nt;\n}\n}\n"
suite.check("a loop's numeric temporary, yield buffer and Array literal are scoped to their instruction (LOOP_ARENA)",
            !LoopArena.foreign_locals?(scoped, []) &&
            LoopArena.foreign_locals?("mrb_value bc2cpp_nt;\nr3 = bc2cpp_nt;\n", []) &&
            LoopArena.foreign_locals?("{ mrb_value bc2cpp_tmp;\n}\n", []) &&
            !LoopArena.foreign_locals?("  {\n    mrb_value blkcall_args[] = { r6, r7 };\n    r5 = bc2cpp_yield_argv(M, r5, 2, " \
                                       "blkcall_args);\n  }\n", []) &&
            LoopArena.foreign_locals?("mrb_value blkcall_args[2];\n", []) &&
            !LoopArena.foreign_locals?("  {\n    mrb_value elems[] = { r6, r7 };\n    r5 = mrb_ary_new_from_values(M, 2, " \
                                       "elems);\n  }\n", []) &&
            LoopArena.foreign_locals?("mrb_value elems[2];\n", []))

# CALLEE_ARENA: a declared-return guard's `X_impl` runs its body through `X_impl_unguarded`, and gives that body's
# arena entries back as an unguarded one does.
require_relative '../../tools/bc2cpp/callee_arena'
guarded = "static inline mrb_value X_impl_unguarded(mrb_value self) {\n  return mrb_ary_new(M);\n}\n" \
          "mrb_value X_impl(mrb_value self) {\n  mrb_value bc2cpp_declared_ret = X_impl_unguarded(self);\n" \
          "  return bc2cpp_declared_ret;\n}\n"
suite.check("a declared-return guard's X_impl gives its body's arena entries back (CALLEE_ARENA)",
            CalleeArena.wrap_code(guarded, 'X_impl').to_s.include?(CalleeArena::CLOSE))

# BOUNDED_CALLEE: a body that only jumps forward and calls compiled bodies that give their entries back or are bounded
# themselves keeps its arena; a backward jump, a by-name call, recursion, a cycle, a resumable or unknown callee, and
# a run of bounded callees past BOUNDED_CALLEE_COST keep the exit.
bounded_unit = lambda do
  fn = ->(impl, body, pre = '') { { impl: impl, code: "#{pre}mrb_value #{impl}(mrb_value self) {\n#{body}}\n" } }
  chain = (1..CalleeArena::BOUNDED_CALLEE_COST).map do |i|
    fn.call("C#{i}_impl", i == 1 ? "  return mrb_ary_new(M);\n" : "  return C#{i - 1}_impl(M, self);\n")
  end
  units = [fn.call('Leaf_impl', "  return mrb_ary_new(M);\n"),
           fn.call('Loop_impl', "  L0:;\n  r1 = mrb_ary_new(M);\n  if (x) goto L0;\n  return r1;\n"),
           fn.call('Mid_impl', "  if (x) goto L1;\n  r1 = Leaf_impl(M, self);\n  L1:;\n  return Loop_impl(M, self);\n"),
           fn.call('Back_impl', "  L0:;\n  r1 = Leaf_impl(M, self);\n  if (x) goto L0;\n  return r1;\n"),
           fn.call('Named_impl', "  r1 = Leaf_impl(M, self);\n  return mrb_funcall(M, self, \"x\", 0);\n"),
           fn.call('Ext_impl', "  return Other_impl(M, self);\n"),
           fn.call('Rec_impl', "  if (x) goto L1;\n  return Rec_impl(M, self);\n  L1:;\n  return self;\n"),
           fn.call('A_impl', "  return B_impl(M, self);\n"), fn.call('B_impl', "  return A_impl(M, self);\n"),
           fn.call('Res_impl', "  bc2cpp_resumable_init(M);\n  L0:;\n  goto L0;\n"),
           fn.call('UsesRes_impl', "  return Res_impl(M, self);\n"),
           fn.call('G_impl', "  mrb_value bc2cpp_declared_ret = G_impl_unguarded(M, self);\n  return bc2cpp_declared_ret;\n",
                   "static inline mrb_value G_impl_unguarded(mrb_value self) {\n  return Mid_impl(M, self);\n}\n"),
           *chain, fn.call('Over_impl', "  return C#{chain.size}_impl(M, self);\n")]
  CalleeArena.wrap!(units).to_h { |u| [u[:impl].delete_suffix('_impl'), u[:code].include?(CalleeArena::CLOSE)] }
end
wrapped = bounded_unit.call
suite.check('a forward-only body over bounded or wrapped callees keeps its arena (BOUNDED_CALLEE)',
            wrapped.values_at('Leaf', 'Mid', 'G', "C#{CalleeArena::BOUNDED_CALLEE_COST}").none? && wrapped['Loop'])
suite.check('a backward jump, a by-name call, recursion, a cycle, an unknown or resumable callee and a long chain keep it',
            wrapped.values_at('Back', 'Named', 'Ext', 'Rec', 'A', 'B', 'UsesRes', 'Over').all? && !wrapped['Res'])
ENV['BC2CPP_CALLEE_ARENA_BOUNDED'] = '0'
begin
  unbounded = bounded_unit.call
ensure
  ENV.delete('BC2CPP_CALLEE_ARENA_BOUNDED')
end
suite.check('BC2CPP_CALLEE_ARENA_BOUNDED=0 wraps every body that calls or jumps again',
            unbounded.values_at('Mid', 'G', 'C2').all? && !unbounded['Leaf'])

# RegisterFlow: a send an inlined block skips is a normal edge (SEND_SKIP_LABEL names it the way both emitters spell
# their end label), and a by-reference lambda is read in place only when it is called where it is written.
require_relative '../../tools/bc2cpp/register_flow'
require_relative '../../tools/bc2cpp/codegen_guarded_block_inline'
require_relative '../../tools/bc2cpp/codegen_loop_inline'
skip_region = { sendb_addr: 42 }
suite.check('both inlined-block end labels name their send for RegisterFlow (SEND_SKIP)',
            [CodeGen.allocate.guarded_inline_end_label(skip_region), CodeGen.allocate.range_each_end_label(skip_region)]
              .map { |label| RegisterFlow::SEND_SKIP_LABEL.match(label)&.[](1) } == %w[42 42])
suite.check('a by-reference lambda called in place is read in place; one kept to run later is not',
            RegisterFlow.lambdas_called_in_place?('r4 = [&](struct RArray *p) { return ARY_PTR(p)[0]; }(mrb_ary_ptr(r4));') &&
            RegisterFlow.lambdas_called_in_place?('r5 = f(M, [&]() { mrb_value a[] = { r6 }; return g(M, a); }(), r5);') &&
            !RegisterFlow.lambdas_called_in_place?('auto f = [&]() { r4 = r5; }; f();') &&
            !RegisterFlow.lambdas_called_in_place?('auto f = [&]() { return "}"; };'))
suite.check("a lambda's return does not leave the method",
            RegisterFlow.without_lambdas('r4 = [&](struct RArray *p) { return 1; }(x);') == 'r4 = (x);')

SOURCE = <<~RUBY
  class GcRoot
    KEEP = []
    attr_accessor :cur

    def initialize
      @list = Array.new(4) { |i| "item\#{i}" }
      @table = { a: "va" + "x", b: "vb" + "y" }
      @cells = ["c0" + "x", "c1" + "x", "c2" + "x"]
      @cur = "cur" + "x"
      @peer = self
      # IMMEDIATE_OLD: @flag only ever holds immediates; @mode also holds a String, so it keeps its root.
      @flag = :on
      @mode = "busy" + "x"
      # Built here, so the funcall that ran #new has already dropped its arena entries: the slot is the only owner.
      $gcr_slot = ["g0" + "x", "g1" + "x"]
      # A proc block: Array#map hands each element to it directly (no VM stack), and it clears the Array by name.
      @clear_blk = proc { |e| $gcr_slot.send(:clear); churn; e.inspect }
    end

    # A full collection, then enough allocation that a freed cell is handed out again and stays referenced.
    def churn
      GC.start
      n = 0
      while n < 400
        KEEP << [n, n, "s\#{n}"]
        n += 1
      end
      nil
    end

    def take_list
      r = @list
      @list = []
      r
    end

    # The shipped bug: the old value comes back from a callee and is iterated, with a GC inside the loop.
    def ivar_return
      got = take_list
      seen = []
      got.each do |e|
        churn
        seen << e
      end
      [got.size, seen.size, got.inspect]
    end

    def ivar_local
      r = @list
      @list = nil
      churn
      r.inspect
    end

    def gvar_overwrite
      r = $gcr_slot
      $gcr_slot = nil
      churn
      r.inspect
    end

    def ary_overwrite
      a = @cells
      r = a[1]
      a[1] = nil
      churn
      r.inspect
    end

    def hash_overwrite
      h = @table
      r = h[:a]
      h[:a] = 1
      churn
      r.inspect
    end

    def ary_clear
      a = @cells
      r = a[0]
      a.clear
      churn
      r.inspect
    end

    def ary_replace
      a = @cells
      r = a[2]
      a.replace([1])
      churn
      r.inspect
    end

    # By name: `send` dispatches at run time to the core native, which does not root the element it unlinks.
    # The compiled read of the element is what keeps it alive across that call (ELEMENT_READ_ROOTS).
    def ary_clear_by_name
      a = @cells
      r = a[0]
      a.send(:clear)
      churn
      r.inspect
    end

    def ary_store_by_name
      a = @cells
      r = a[1]
      a.send(:[]=, 1, nil)
      churn
      r.inspect
    end

    def hash_clear_by_name
      h = @table
      r = h[:a]
      h.send(:clear)
      churn
      r.inspect
    end

    # An inlined loop over the live Array: each iteration's element is used after a by-name call that clears the Array.
    def each_clear_by_name
      a = @cells
      seen = []
      a.each do |e|
        a.send(:clear)
        churn
        seen << e
      end
      seen.inspect
    end

    # The element is an argument: the callee holds it in a C local, and the caller no longer uses it after the call.
    def take_and_clear(x)
      @cells.send(:clear)
      churn
      x.inspect
    end

    def arg_clear_by_name
      r = @cells[0]
      take_and_clear(r)
    end

    def map_proc_clear
      $gcr_slot = @cells
      mapped = $gcr_slot.map(&@clear_blk)
      mapped.inspect
    end

    def map_clear_by_name
      a = @cells
      mapped = a.map do |e|
        a.send(:clear)
        churn
        e.inspect
      end
      mapped.inspect
    end

    # The same read in bodies compiled outside the method's own pass: a rescue's try body, a block that stays a
    # function, a rescue inside such a block, a block inside a rescue, a nested rescue and an inlined loop body.
    def rescue_clear_by_name
      a = @cells
      r = a[0]
      a.send(:clear)
      churn
      r.inspect
    rescue StandardError => e
      e.message
    end

    def with_block = yield

    def block_clear_by_name
      with_block do
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        r.inspect
      end
    end

    def block_rescue_clear_by_name
      with_block do
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        r.inspect
      rescue StandardError => e
        e.message
      end
    end

    def rescue_block_clear_by_name
      with_block do
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        r.inspect
      end
    rescue StandardError => e
      e.message
    end

    def nested_rescue_clear_by_name
      begin
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        r.inspect
      rescue ArgumentError => e
        e.message
      end
    rescue StandardError => e
      e.message
    end

    def ensure_clear_by_name
      a = @cells
      r = a[0]
      a.send(:clear)
      churn
      r.inspect
    ensure
      @m1 = :done
    end

    def loop_body_clear_by_name
      out = nil
      [1].each do
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        out = r.inspect
      end
      out
    end

    # ELEMENT_READ_BODIES: reads the liveness test in those bodies must still root. The value outlives the call that
    # unlinks it through a copy, an outer register the try body aliases, a register the enclosing method keeps, a
    # break value, or the next iteration.
    def rescue_alias_clear_by_name
      r = nil
      begin
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
      rescue StandardError => e
        e.message
      end
      r.inspect
    end

    def block_copy_clear_by_name
      with_block do
        a = @cells
        r = a[0]
        s = r
        a.send(:clear)
        churn
        s.inspect
      end
    end

    def loop_inline_clear_by_name
      out = nil
      [1].each do |i|
        a = @cells
        r = a[0]
        a.send(:clear)
        churn
        out = [i, r.inspect]
      end
      out
    end

    def loop_out_clear_by_name
      out = nil
      [1].each { |i| out = @cells[i - 1] }
      @cells.send(:clear)
      churn
      out.inspect
    end

    def loop_break_clear_by_name
      v = [1].each { |i| break @cells[i - 1] }
      @cells.send(:clear)
      churn
      v.inspect
    end

    def loop_next_iter_clear_by_name
      prev = nil
      [1, 2].each do |i|
        if i == 1
          prev = @cells[0]
        else
          @cells.send(:clear)
          churn
        end
      end
      prev.inspect
    end

    # Reads whose value is dead before any call: the body's liveness test leaves them unrooted.
    def rescue_dead_read
      a = @cells
      x = a[0] ? 1 : 2
      churn
      x
    rescue StandardError => e
      e.message
    end

    def block_dead_read
      with_block do
        a = @cells
        x = a[0] ? 1 : 2
        churn
        x
      end
    end

    def loop_dead_read
      n = 0
      [1].each do |i|
        n += @cells[0] ? i : 2
        churn
      end
      n
    end

    def hash_store_by_name
      h = @table
      r = h[:a]
      h.send(:[]=, :a, 1)
      churn
      r.inspect
    end

    # Only PURE_CALLS run between the read and its use (an ivar read, allocations): nothing can unlink the element.
    def pure_between
      a = @cells
      r = a[2]
      pair = [@cur, :k]
      [r, pair]
    end

    # Neither a Hash literal whose keys are literals (HASH_LITERAL_KEYS) nor `===` on a literal (EQQ_LITERAL_NATIVE)
    # runs Ruby code, so a read held across them needs no root.
    def literal_between
      r = @cells[2]
      h = { a: 1, "s" => 2, 3 => r }
      w = case @mode when "busy" then 1 when 7 then 2 else 3 end
      [r, h.size, w]
    end

    def flip_flag
      @flag = @flag == :on ? true : nil
    end

    # The slot's pool is immediates only: the replaced value needs no root, and the case matches with roots off too.
    def imm_flag_overwrite
      flip_flag
      r = @flag
      @flag = :off
      churn
      r.inspect
    end

    # The store is of an immediate, but the value it replaces is the String the constructor stored.
    def mixed_slot_overwrite
      r = @mode
      @mode = :idle
      churn
      r.inspect
    end

    # KEEP_OLD_BATCH: two stores in a row root both replaced values with one call before the first store.
    def batch_overwrite
      a = @list
      m = @mode
      @list = nil
      @mode = :idle
      churn
      [a, m].inspect
    end

    def attr_overwrite
      r = cur
      self.cur = nil
      churn
      r.inspect
    end

    # A writer called on another receiver runs the synthesized `cur=` (GcRoot_cur_eq_impl), whose store roots what it
    # replaces through the shared embedded store (EMBED_STORE_OUTLINED).
    def peer_attr_overwrite
      o = @peer
      r = o.cur
      o.cur = nil
      churn
      r.inspect
    end

    # ELEMENT_READ_SUMMARY: a compiled callee (a `$`-escaped name) that unlinks the element by name and collects. The
    # caller's only call between the read and the use is that direct call, and its root must stay.
    def zap!
      @cells.send(:clear)
      churn
    end

    def callee_unlinks
      r = @cells[0]
      zap!
      r.inspect
    end

    # The callee between the read and the use runs no Ruby code and unlinks nothing (its stores replace immediates
    # and restore no arena), so the read is not rooted. Long enough not to be inlined (INLINE_CALL_MAX_INSNS).
    def mark_all
      @m1 = :a; @m2 = :b; @m3 = :c; @m4 = :d; @m5 = :e; @m6 = :f; @m7 = :g
      @m8 = :h; @m9 = :i; @m10 = :j; @m11 = :k; @m12 = :l; @m13 = :m
      nil
    end

    def clean_callee_between
      r = @cells[2]
      mark_all
      [r, @m13]
    end

    # CALLEE_ARENA (callee_arena.rb): a direct callee gives back its arena entries on return. These callees overwrite
    # or unlink a value their caller still holds and allocate, so the exit has entries to drop; the store's root is
    # what must survive it. Each has a block or a loop, so it stays a direct call (not inlined).
    def reset_list
      @list = Array.new(3) { |i| "new\#{i}" }
      @tmp = [1, 2, 3]
      nil
    end

    def callee_store_kept
      r = @list
      reset_list
      churn
      r.inspect
    end

    def drop_cell
      n = 0
      while n < 2
        @tmp = [n, n]
        n += 1
      end
      @cells.pop
      nil
    end

    def callee_pop_kept
      r = @cells[2]
      drop_cell
      churn
      r.inspect
    end

    # The result of a callee that made garbage first: the exit roots it again after dropping the rest.
    def fresh_pair
      junk = Array.new(3) { |i| "junk\#{i}" }
      ["pair" + "x", junk.size]
    end

    def callee_result
      r = fresh_pair
      churn
      r.inspect
    end

    def garbage(n)
      a = Array.new(2) { |i| "g\#{i}" }
      [a, n].size
    end

    # The arena across many direct calls that each allocate: flat when each call gives its entries back. The index
    # comes from a C Proc the scenario stores in $gcr_arena.
    def arena_flat
      before = $gcr_arena.call
      i = 0
      while i < 300
        garbage(i)
        i += 1
      end
      $gcr_arena.call - before
    end

    # BOUNDED_CALLEE (callee_arena.rb): bounded_mid only jumps forward and calls the bounded mark_all, so it keeps its
    # arena; its fresh result is still rooted there. deep recurses, so each level keeps its exit.
    def bounded_mid(n)
      m = mark_all
      n > 0 ? ["mid" + "x", m] : [m]
    end

    def bounded_caller
      r = bounded_mid(1)
      churn
      r.inspect
    end

    def deep(n)
      return "d" + "x" if n == 0
      deep(n - 1)
    end

    def deep_flat
      before = $gcr_arena.call
      r = deep(300)
      [$gcr_arena.call - before, r]
    end

    # LOOP_ARENA (loop_arena.rb): the element read is rooted each iteration (the callee may unlink it), so the loop's
    # backward jump is what gives those entries back.
    def touch(e)
      n = 0
      while n < 2
        n += 1
      end
      e.inspect
    end

    def loop_flat
      list = @cells
      before = $gcr_arena.call
      i = 0
      while i < 300
        touch(list[i % 3])
        i += 1
      end
      $gcr_arena.call - before
    end
  end
RUBY

OWNERS = %w[GcRoot].freeze
CASES = %w[ivar_return ivar_local gvar_overwrite ary_overwrite hash_overwrite ary_clear ary_replace
           attr_overwrite peer_attr_overwrite ary_clear_by_name ary_store_by_name hash_clear_by_name hash_store_by_name
           each_clear_by_name map_clear_by_name map_proc_clear arg_clear_by_name mixed_slot_overwrite
           batch_overwrite callee_unlinks rescue_clear_by_name block_clear_by_name block_rescue_clear_by_name
           rescue_block_clear_by_name nested_rescue_clear_by_name ensure_clear_by_name loop_body_clear_by_name
           rescue_alias_clear_by_name block_copy_clear_by_name loop_inline_clear_by_name loop_out_clear_by_name loop_break_clear_by_name
           loop_next_iter_clear_by_name callee_store_kept].freeze
# Stores through an attr writer, inlined (attr_overwrite) or the synthesized writer (peer_attr_overwrite).
WRITER_CASES = %w[attr_overwrite peer_attr_overwrite].freeze
# CALLEE_ARENA: a value a callee's store root keeps across that callee's arena exit (BC2CPP_CALLEE_ARENA_KEPT=0
# drops it).
KEPT_CASES = %w[callee_store_kept].freeze
# Cases that need no store root, so they match with the roots switched off too. callee_pop_kept's root is
# GC_KEEP_REMOVED's, which stays on; callee_result's is its callee's arena exit (CALLEE_ARENA).
UNROOTED_CASES = %w[pure_between literal_between imm_flag_overwrite clean_callee_between rescue_dead_read block_dead_read
                    loop_dead_read callee_pop_kept callee_result bounded_caller].freeze

SCENARIO = <<~CPP
  static mrb_value gcr_arena_idx(mrb_state* M, mrb_value) { return mrb_fixnum_value(M->gc.arena_idx); }
  static int scenario(mrb_state* M) {
    const char* which = getenv("GCR_CASE");
    mrb_gv_set(M, mrb_intern_lit(M, "$gcr_arena"), mrb_obj_value(mrb_proc_new_cfunc(M, gcr_arena_idx)));
    mrb_value obj = mrb_funcall_argv(M, mrb_obj_value(mrb_class_get(M, "GcRoot")), mrb_intern_lit(M, "new"), 0, nullptr);
    call(M, which, obj, which);
    return 0;
  }
CPP

# [{case => [interpreted line, compiled line]}, built]: every case in its own process.
def run_cases(dir, build, names = CASES + UNROOTED_CASES)
  code, err = Bc2cppFixtureRuntime.generate(SOURCE, dir, core: true, only_owners: OWNERS)
  built, results = Bc2cppFixtureRuntime.run(dir, err, OWNERS, "#include <cstdlib>\n#{SCENARIO}", build: build, full: true,
                                            envs: names.map { |c| { 'GCR_CASE' => c } })
  return [code, nil, false] unless built

  per_case = names.zip(results).to_h do |name, (output, ok)|
    sections = Bc2cppFixtureRuntime.sections(output)
    plain = ->(lines) { lines.to_a.reject { |l| l.start_with?('  dispatches=') } }
    [name, { interpreted: plain.call(sections['interpreted']), compiled: plain.call(sections['compiled']), ok: ok }]
  end
  [code, per_case, true]
end

build = ENV['CC_GENERATED_ONLY'] == '1' ? nil : Bc2cppFixtureRuntime.full_or_build

Dir.mktmpdir('bc2cpp-gc-root') do |dir|
  code, err = Bc2cppFixtureRuntime.generate(SOURCE, dir, core: true, only_owners: OWNERS)
  # EMBED_STORE_OUTLINED: bc2cpp_embed_store keeps the old slot value itself (bc2cpp.rb); EMBED_STORE_AT names the
  # slot by its offset.
  embed_at = ->(field) { /bc2cpp_embed_store_at(?:_unfrozen)?\(M, \w+, self, offsetof\(GcRoot_ivars, #{field}\) \/ / }
  embedded_store = lambda do |field|
    code.include?("bc2cpp_keep_old(M, ((GcRoot_ivars*)DATA_PTR(self))->#{field});") ||
      code.match?(/bc2cpp_embed_store(?:_unfrozen)?\(M, self, &\(\(GcRoot_ivars\*\)DATA_PTR\(self\)\)->#{field}, /) ||
      code.match?(embed_at.call(field))
  end
  suite.check('an embedded ivar store roots the value it replaces',
              code.include?('bc2cpp_keep_old(M, ((GcRoot_ivars*)') || code.include?('bc2cpp_embed_store'))
  suite.check('the global, element and attr_writer stores root theirs',
              code.include?('bc2cpp_gv_set(M,') && code.include?('bc2cpp_keep_old(M, ARY_PTR(a)[n]);') &&
              embedded_store.call('ivar_cur'))
  suite.check('a Hash store looks the old value up first', code.include?('bc2cpp_hash_aset(M,'))
  # KEEP_FUSE: a root right after its read is the read's `_kept` form (checked with BC2CPP_KEEP_FUSE=0 below).
  rooted_read = /bc2cpp_ary_entry_kept\(M, r\d+, 0\);|bc2cpp_ary_entry\(M, r\d+, 0\);.*?bc2cpp_keep\(M, r\d+\);/m
  fused_names = KeepFuse::KEPT.values
  roots = ->(text) { text.include?('bc2cpp_keep(') || fused_names.any? { |name| text.include?("#{name}(M, ") } }
  suite.check('an element read is rooted where a by-name call may unlink it', code.match?(rooted_read))
  pure_body = ->(text) { text[/GcRoot_pure_between_impl\(mrb_state\* M, mrb_value self\) \{.*?\n\}\n/m].to_s }
  suite.check('an element read followed only by PURE_CALLS is not rooted',
              pure_body.call(code).include?('bc2cpp_ary_entry(M,') && !roots.call(pure_body.call(code)))
  literal_body = code[/GcRoot_literal_between_impl\(mrb_state\* M, mrb_value self\) \{.*?\n\}\n/m].to_s
  suite.check('a read held across a literal-keyed Hash literal and a literal `===` is not rooted',
              literal_body.include?('mrb_hash_new_capa(M, 3)') && literal_body.include?('bc2cpp_equal_literal(M, ') &&
              !roots.call(literal_body))
  suite.check('a slot holding only immediates replaces its value unrooted (IMMEDIATE_OLD)',
              !embedded_store.call('ivar_flag') && code.include?('/* IMMEDIATE_OLD */'))
  suite.check('a slot that also holds a String roots the value an immediate store replaces',
              embedded_store.call('ivar_mode'))
  body_of = ->(text, name) { text[/GcRoot_#{name}_impl\(mrb_state\* M, mrb_value self\) \{.*?\n\}\n/m].to_s }
  writer_body = ->(text) { text[/GcRoot_cur_eq_impl\(mrb_state\* M, mrb_value self, mrb_value arg\) \{.*?\n\}\n/m].to_s }
  suite.check('the synthesized attr_writer stores through the shared embedded store (EMBED_STORE_OUTLINED)',
              writer_body.call(code).include?('return bc2cpp_embed_store_unfrozen(M, self, ' \
                                              '&((GcRoot_ivars*)DATA_PTR(self))->ivar_cur, arg);') &&
              body_of.call(code, 'peer_attr_overwrite').include?('GcRoot_cur_eq_impl(M, '))
  Dir.mktmpdir('bc2cpp-gc-root-inline-store') do |inline_dir|
    ENV['BC2CPP_EMBED_STORE_OUTLINED'] = '0'
    begin
      inline, = Bc2cppFixtureRuntime.generate(SOURCE, inline_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_EMBED_STORE_OUTLINED')
    end
    suite.check('BC2CPP_EMBED_STORE_OUTLINED=0 keeps and stores in the writer itself',
                writer_body.call(inline).include?('bc2cpp_keep_old(M, ((GcRoot_ivars*)DATA_PTR(self))->ivar_cur);') &&
                writer_body.call(inline).include?('return arg;') &&
                !writer_body.call(inline).include?('bc2cpp_embed_store'))
  end
  unlink_body = body_of.call(code, 'callee_unlinks')
  unlink_start = unlink_body.index('GcRoot_zap$21_impl(M, ') || unlink_body.index('CALL_INLINE GcRoot#zap! (')
  suite.check('a read held across an unlinking callee keeps its root before the callee runs',
              unlink_start && roots.call(unlink_body[0...unlink_start]))
  suite.check('a read held only across clean direct calls is not rooted (ELEMENT_READ_SUMMARY)',
              body_of.call(code, 'clean_callee_between').include?('GcRoot_mark_all_impl(M, ') &&
              !roots.call(body_of.call(code, 'clean_callee_between')) && !code.include?('KEEP_SUMMARY'))
  try_body = code[/GcRoot_rescue_clear_by_name_impl_rescue_try\(mrb_state\* M, void\* ud\) \{.*?\n\}\n/m].to_s
  suite.check('a try body roots its element read, and the method around it does not',
              try_body.match?(rooted_read) && !roots.call(body_of.call(code, 'rescue_clear_by_name')))
  # ELEMENT_READ_BODIES: the read whose value only feeds a branch is not rooted in a try body, a block function or an
  # inlined loop body; BC2CPP_ELEMENT_READ_BODIES=0 roots each again.
  dead_bodies = lambda do |text|
    try = text[/GcRoot_rescue_dead_read_impl_rescue_try\(mrb_state\* M, void\* ud\) \{.*?\n\}\n/m].to_s
    block = text[/^static mrb_value GcRoot_block_dead_read_block_fallback_\d+_impl\(mrb_state\* M, mrb_value self\) \{.*?\n\}\n/m].to_s
    loop = body_of.call(text, 'loop_dead_read')
    [try, block, loop]
  end
  # The `@cells[0]` read's destination is never rooted (a loop's own element root is another register).
  read_rooted = lambda do |body|
    dest, kept = body.match(/(r\d+) = bc2cpp_ary_entry(_kept)?\(M, r\d+, (?!bc2cpp_each_i)[^;]*\);/)&.captures
    dest && (kept || body.include?("bc2cpp_keep(M, #{dest});"))
  end
  dead = dead_bodies.call(code)
  suite.check('a dead read in a try body, a block function and a loop body is not rooted (ELEMENT_READ_BODIES)',
              dead.all? { |body| body.include?('bc2cpp_ary_entry(M,') && !read_rooted.call(body) })
  Dir.mktmpdir('bc2cpp-gc-root-bodies') do |bodies_dir|
    ENV['BC2CPP_ELEMENT_READ_BODIES'] = '0'
    begin
      unnarrowed, = Bc2cppFixtureRuntime.generate(SOURCE, bodies_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_ELEMENT_READ_BODIES')
    end
    suite.check('BC2CPP_ELEMENT_READ_BODIES=0 roots them again',
                dead_bodies.call(unnarrowed).all? { |body| read_rooted.call(body) })
  end
  batch_body = ->(text) { text[/GcRoot_batch_overwrite_impl\(mrb_state\* M, mrb_value self\) \{.*?\n\}\n/m].to_s }
  suite.check('a run of slot stores roots the values it replaces in one call (KEEP_OLD_BATCH)',
              batch_body.call(code).include?('bc2cpp_keep_olds2(((GcRoot_ivars*)DATA_PTR(self))->ivar_list, ' \
                                             '((GcRoot_ivars*)DATA_PTR(self))->ivar_mode, M);'))
  Dir.mktmpdir('bc2cpp-gc-root-imm-old') do |imm_dir|
    ENV['BC2CPP_IMMEDIATE_OLD'] = '0'
    ENV['BC2CPP_KEEP_OLD_BATCH'] = '0'
    begin
      imm_off, = Bc2cppFixtureRuntime.generate(SOURCE, imm_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_IMMEDIATE_OLD')
      ENV.delete('BC2CPP_KEEP_OLD_BATCH')
    end
    suite.check('BC2CPP_KEEP_OLD_BATCH=0 roots each store on its own',
                !batch_body.call(imm_off).include?('bc2cpp_keep_olds') &&
                batch_body.call(imm_off).scan('bc2cpp_keep_old(M, ').size == 2)
    suite.check('BC2CPP_IMMEDIATE_OLD=0 roots it again', !imm_off.include?('/* IMMEDIATE_OLD */') &&
                (imm_off.include?('bc2cpp_keep_old(M, ((GcRoot_ivars*)DATA_PTR(self))->ivar_flag);') ||
                 imm_off.include?('&((GcRoot_ivars*)DATA_PTR(self))->ivar_flag, ') ||
                 imm_off.match?(embed_at.call('ivar_flag'))))
  end
  suite.check('an outlined slot store names the slot by its offset, value first (EMBED_STORE_AT)',
              code.match?(embed_at.call('ivar_cur')))
  Dir.mktmpdir('bc2cpp-gc-root-store-at') do |at_dir|
    ENV['BC2CPP_EMBED_STORE_AT'] = '0'
    begin
      at_off, = Bc2cppFixtureRuntime.generate(SOURCE, at_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_EMBED_STORE_AT')
    end
    suite.check('BC2CPP_EMBED_STORE_AT=0 passes the slot address again',
                !at_off.match?(embed_at.call('ivar_cur')) &&
                at_off.match?(/bc2cpp_embed_store(?:_unfrozen)?\(M, self, &\(\(GcRoot_ivars\*\)DATA_PTR\(self\)\)->ivar_cur, /))
  end
  # EMBED_STORE_IMMEDIATE (legacy_cpp.rb): an immediate over an immediate returns before the full keep and barrier;
  # the heap cases above (ivar_return, attr_overwrite, ...) are stores that still take the full form.
  suite.check('an outlined slot store skips the keep and barrier for an immediate over an immediate',
              code.include?('bc2cpp_embed_store_full(M, obj, slot, v)') &&
              !code.include?('#define BC2CPP_NO_EMBED_STORE_IMMEDIATE'))
  Dir.mktmpdir('bc2cpp-gc-root-store-imm') do |imm_dir|
    ENV['BC2CPP_EMBED_STORE_IMMEDIATE'] = '0'
    begin
      imm_store_off, = Bc2cppFixtureRuntime.generate(SOURCE, imm_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_EMBED_STORE_IMMEDIATE')
    end
    suite.check('BC2CPP_EMBED_STORE_IMMEDIATE=0 drops the test',
                imm_store_off.include?('#define BC2CPP_NO_EMBED_STORE_IMMEDIATE 1'))
  end
  Dir.mktmpdir('bc2cpp-gc-root-summary') do |summary_dir|
    ENV['BC2CPP_ELEMENT_READ_SUMMARY'] = '0'
    begin
      unsummarised, = Bc2cppFixtureRuntime.generate(SOURCE, summary_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_ELEMENT_READ_SUMMARY')
    end
    suite.check('BC2CPP_ELEMENT_READ_SUMMARY=0 roots it again',
                roots.call(body_of.call(unsummarised, 'clean_callee_between')))
  end
  Dir.mktmpdir('bc2cpp-gc-root-impure') do |impure_dir|
    ENV['BC2CPP_ELEMENT_READ_PURE'] = '0'
    begin
      impure, = Bc2cppFixtureRuntime.generate(SOURCE, impure_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_ELEMENT_READ_PURE')
    end
    suite.check('BC2CPP_ELEMENT_READ_PURE=0 roots that read again', roots.call(pure_body.call(impure)))
  end
  adjacent_root = /^\s*(r\d+) = bc2cpp_ary_entry\(M, r\d+, [^;\n]*\);\n\s*bc2cpp_keep\(M, \1\);/
  suite.check('a rooted element read calls bc2cpp_ary_entry_kept, and no root is left to fuse (KEEP_FUSE)',
              code.match?(/= bc2cpp_ary_entry_kept\(M, r\d+, /) && !code.match?(adjacent_root) &&
              KeepFuse.apply(code) == code)
  Dir.mktmpdir('bc2cpp-gc-root-fuse') do |fuse_dir|
    ENV['BC2CPP_KEEP_FUSE'] = '0'
    begin
      unfused, = Bc2cppFixtureRuntime.generate(SOURCE, fuse_dir, core: true, only_owners: OWNERS)
    ensure
      ENV.delete('BC2CPP_KEEP_FUSE')
    end
    suite.check('BC2CPP_KEEP_FUSE=0 roots each read on its own line',
                unfused.match?(adjacent_root) &&
                !fused_names.any? { |name| unfused.include?(name) })
  end

  if build.nil?
    puts '  SKIP gc root behaviour: needs a full-core libmruby (BC2CPP_MRUBY_FULL, or rake and g++)'
  else
    arena_scenario = <<~CPP
      static int scenario(mrb_state* M) {
        int ai = mrb_gc_arena_save(M);
        mrb_value value = mrb_str_new_lit(M, "retained");
        mrb_gc_arena_restore(M, ai);
        #ifdef MRB_GC_RED
        // Exercise the ROM-object fast path without requiring a ROM fixture.
        unsigned color = mrb_basic_ptr(value)->gc_color;
        mrb_basic_ptr(value)->gc_color = MRB_GC_RED;
        bc2cpp_root(M, value);
        if (M->gc.arena_idx != ai) return 6;
        mrb_basic_ptr(value)->gc_color = color;
        #endif
        bc2cpp_root(M, value);
        if (M->gc.arena_idx != ai + 1) return 1;
        for (int n = 0; n < 1000; ++n) bc2cpp_root(M, value);
        bc2cpp_root(M, mrb_fixnum_value(1));
        if (M->gc.arena_idx != ai + 1) return 2;
        mrb_value other = mrb_str_new_lit(M, "other");
        int before = M->gc.arena_idx;
        bc2cpp_root(M, value);
        if (M->gc.arena_idx != before + 1) return 3;
        bc2cpp_root(M, other);
        mrb_gc_arena_restore(M, ai);
        bc2cpp_root(M, value);
        if (M->gc.arena_idx != ai + 1) return 4;
        mrb_full_gc(M);
        if (RSTRING_LEN(value) != 8 || memcmp(RSTRING_PTR(value), "retained", 8)) return 5;
        #ifndef MRB_GC_FIXED_ARENA
        // Fill the arena through the compiled helper, including its API
        // fallback when the existing buffer runs out of room.
        int count = M->gc.arena_capa + 16;
        mrb_value values = mrb_ary_new_capa(M, count);
        int keep = mrb_gc_arena_save(M);
        for (int n = 0; n < count; ++n) {
          mrb_ary_push(M, values, mrb_str_new_lit(M, "growth"));
          mrb_gc_arena_restore(M, keep);
        }
        for (int n = 0; n < count; ++n)
          bc2cpp_root(M, mrb_ary_entry(values, n));
        mrb_ary_clear(M, values);
        mrb_full_gc(M);
        if (M->gc.arena_idx < keep + count) return 7;
        for (int n = 0; n < count; ++n) {
          mrb_value item = mrb_obj_value(M->gc.arena[keep + n]);
          if (RSTRING_LEN(item) != 6 || memcmp(RSTRING_PTR(item), "growth", 6)) return 8;
        }
        #endif
        return 0;
      }
    CPP
    arena_ok, = Bc2cppFixtureRuntime.run(dir, err, OWNERS, arena_scenario, build: build, full: true, vms: [true])
    suite.check('duplicate arena roots are bounded and a restore requires a fresh root', arena_ok)
    code, rooted, built = run_cases(dir, build, CASES + UNROOTED_CASES + %w[arena_flat loop_flat deep_flat])
    suite.check('fixture builds and runs', built)
    # The arena growth arena_flat reports, compiled: how many entries 300 direct calls left behind.
    flat_growth = ->(results, name = 'arena_flat') { results&.dig(name, :compiled)&.first.to_s[/=> (\d+)\z/, 1]&.to_i }
    if built
      (CASES + UNROOTED_CASES).each do |name|
        r = rooted.fetch(name)
        suite.check("#{name}: the process survives and compiled matches interpreted",
                    r[:ok] && r[:interpreted].size == 1 && r[:compiled] == r[:interpreted])
      end
      exit_open = 'return bc2cpp_arena_exit(M, [&]() __attribute__((always_inline)) -> mrb_value {'
      suite.check('a direct callee gives its arena back on return (CALLEE_ARENA)',
                  body_of.call(code, 'callee_store_kept').include?('GcRoot_reset_list_impl(') &&
                  body_of.call(code, 'reset_list').include?(exit_open))
      n_body = ->(name) { code[/GcRoot_#{name}_impl\(mrb_state\* M, mrb_value self, mrb_value n\) \{.*?\n\}\n/m].to_s }
      suite.check('a forward-only body over a bounded callee keeps its arena; a recursive one keeps its exit (BOUNDED_CALLEE)',
                  body_of.call(code, 'bounded_caller').include?('GcRoot_bounded_mid_impl(') &&
                  n_body.call('bounded_mid').include?('GcRoot_mark_all_impl(') &&
                  !n_body.call('bounded_mid').include?(exit_open) && n_body.call('deep').include?(exit_open))
      deep_growth = rooted['deep_flat'][:compiled].first.to_s[/=> \[(\d+), /, 1]&.to_i
      suite.check("a 300-deep recursion leaves the arena flat (grew #{deep_growth.inspect})",
                  rooted['deep_flat'][:ok] && rooted['deep_flat'][:compiled].first.to_s.end_with?(', "dx"]') &&
                  deep_growth && deep_growth < 16)
      growth = flat_growth.call(rooted)
      suite.check("300 allocating direct calls leave the arena flat (grew #{growth.inspect})",
                  rooted['arena_flat'][:ok] && growth && growth < 16)
      loop_growth = flat_growth.call(rooted, 'loop_flat')
      suite.check("a loop of 300 rooted element reads leaves the arena flat (LOOP_ARENA, grew #{loop_growth.inspect})",
                  rooted['loop_flat'][:ok] && loop_growth && loop_growth < 16)
    end

    Dir.mktmpdir('bc2cpp-gc-root-inline-store-run') do |inline_dir|
      ENV['BC2CPP_EMBED_STORE_OUTLINED'] = '0'
      begin
        _, inline_runs, inline_built = run_cases(inline_dir, build, WRITER_CASES)
      ensure
        ENV.delete('BC2CPP_EMBED_STORE_OUTLINED')
      end
      suite.check('BC2CPP_EMBED_STORE_OUTLINED=0: the inline writer stores keep their values too',
                  inline_built && WRITER_CASES.all? do |name|
                    inline_runs[name][:ok] && inline_runs[name][:compiled] == inline_runs[name][:interpreted]
                  end)
    end
    Dir.mktmpdir('bc2cpp-gc-root-kept-off') do |kept_dir|
      ENV['BC2CPP_CALLEE_ARENA_KEPT'] = '0'
      begin
        _, unkept, kept_built = run_cases(kept_dir, build, KEPT_CASES)
      ensure
        ENV.delete('BC2CPP_CALLEE_ARENA_KEPT')
      end
      suite.check('the build whose arena exits keep no store roots compiles', kept_built)
      if kept_built
        lost = KEPT_CASES.reject { |name| unkept[name][:ok] && unkept[name][:compiled] == unkept[name][:interpreted] }
        suite.check('without the kept records each callee store loses the value its caller holds',
                    lost.sort == KEPT_CASES.sort)
      end
    end
    Dir.mktmpdir('bc2cpp-gc-root-callee-arena-off') do |arena_dir|
      ENV['BC2CPP_CALLEE_ARENA'] = '0'
      begin
        _, grown, grown_built = run_cases(arena_dir, build, ['arena_flat'])
      ensure
        ENV.delete('BC2CPP_CALLEE_ARENA')
      end
      growth = grown_built && flat_growth.call(grown)
      suite.check("BC2CPP_CALLEE_ARENA=0 keeps every callee's entries (grew #{growth.inspect})",
                  grown_built && growth && growth >= 300)
    end
    Dir.mktmpdir('bc2cpp-gc-root-loop-arena-off') do |loop_dir|
      ENV['BC2CPP_LOOP_ARENA'] = '0'
      begin
        _, grown, grown_built = run_cases(loop_dir, build, ['loop_flat'])
      ensure
        ENV.delete('BC2CPP_LOOP_ARENA')
      end
      growth = grown_built && flat_growth.call(grown, 'loop_flat')
      suite.check("BC2CPP_LOOP_ARENA=0 keeps each iteration's root (grew #{growth.inspect})",
                  grown_built && growth && growth >= 300)
    end

    Dir.mktmpdir('bc2cpp-gc-root-off') do |off_dir|
      ENV['BC2CPP_GC_KEEP_OVERWRITTEN'] = '0'
      begin
        _, unrooted, off_built = run_cases(off_dir, build)
      ensure
        ENV.delete('BC2CPP_GC_KEEP_OVERWRITTEN')
      end
      suite.check('the switched-off build compiles', off_built)
      if off_built
        UNROOTED_CASES.each do |name|
          r = unrooted.fetch(name)
          suite.check("#{name}: needs no root, so it matches switched off too",
                      r[:ok] && r[:interpreted].size == 1 && r[:compiled] == r[:interpreted])
        end
        diverged = CASES.reject do |name|
          r = unrooted.fetch(name)
          r[:ok] && r[:compiled] == r[:interpreted]
        end
        suite.check('without the roots every case loses its value (each site needs its root)',
                    diverged.sort == CASES.sort)
        puts "  (switched off, these diverge: #{diverged.join(', ')})"
      end
    end
  end
end

suite.finish!
