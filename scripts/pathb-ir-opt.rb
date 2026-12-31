# frozen_string_literal: true
# Path B: IR-to-IR passes shared by the back ends (docs/notes/pathb-ir-passes.md). Reads the IR text of
# scripts/pathb-dump.rb --ir and writes the same IR with the passes applied; every back end that reads that text can run
# them, and the device pass of scripts/sycl-build.rb does so when NFCXX_IR_OPT=inline is set.
#
# Usage: ruby scripts/pathb-ir-opt.rb [--inline] [--max-depth=N] [--report] [FILE.ir | -] > out.ir
#
#   --inline     call inlining. A statement (let %D T (call T &"f" ARGS...)) or (eval (call T &"f" ARGS...)) of a function
#                of the module is replaced by f's body. f's ids become fresh ids of the caller, its slots become caller
#                slots with new names (hoisted to the caller's header), its parameters are bound to the arguments, and
#                its final return becomes (let %D T OPERAND). A callee is inlined only when its returns are all in tail
#                position (none, or the last statement); refused callees are: constructors and destructors, sret, hidden-result, byval
#                and ellipsis parameters, struct or array results, struct parameters, printf, recursion, goto and
#                label, and work-group statics (the emitters key those by their function). Rounds repeat for nested calls,
#                up to --max-depth (default 4, the device inliner's depth in pathb-ptx-emit).
#   --hoist-pure a call of a pure function (no writes outside its frame, nothing opaque, nothing that throws) in a loop, with
#                invariant arguments that the loop cannot change what it reads, is memoised per entry to the loop (hoist_pure_pass).
#   --report     the number of calls inlined and the refusal reasons, on stderr.
#   --device-module   the IR is a GPU device image (the CUDA driver's device pass): no other unit calls its functions, so
#                a function referred to once is inlined whatever its size or linkage (find_called_once).
#   --unswitch   with --device-module: a loop that tests a local scalar it never writes is copied under one test made
#                before it (unswitch_pass), after --sroa
#   --sroa       scalar replacement with unrolling and constant propagation (below); --jobs=N shares its functions out among
#                N forked workers under scripts/pathb-ir-opt-par.rb (this script alone is serial).
#   --prune-unused   drop the functions and objects that no definition of external linkage reaches (prune_pass, below)
#   --prune-unreachable=SUBSTR   drop the functions and the global or data objects that no function whose name contains SUBSTR
#                reaches, by name (prune_pass). With --inline or --sroa this is the default for a SYCL device module
#                (__nfcxx_sycl_entry_ kernels); --no-prune keeps every function.
#
# Exit status: 0 written; 1 malformed IR (on stderr).

# YJIT, where the Ruby has it (3.3 or later, built with it): the passes take about half the time on a large module (a
# link-time module of 11.7 MB: 26 s to 12 s, docs/notes/pathb-lto.md), and the output is the same. PATHB_IR_OPT_JIT=0 keeps
# the interpreter (the variable of scripts/pathb-ir-opt-par.rb). A Ruby without YJIT runs as before.
if RUBY_ENGINE == "ruby" && defined?(RubyVM::YJIT) && RubyVM::YJIT.respond_to?(:enable) && ENV["PATHB_IR_OPT_JIT"] != "0"   # (CRuby only: mruby's defined? raises on RubyVM)
  RubyVM::YJIT.enable
end

class BadIR < StandardError; end

# A map keyed by object identity (what Hash#compare_by_identity gave): the key is its object_id, and the entry keeps the
# key object, so its id cannot be reused while the map holds it. The pinned mruby has no compare_by_identity.
class IdentityMap
  def initialize
    @h = {}
  end

  def [](k)
    e = @h[k.object_id]
    e && e[1]
  end

  def []=(k, v)
    @h[k.object_id] = [k, v]
    v
  end

  def fetch(k)
    e = @h[k.object_id]
    return e[1] if e
    block_given? ? yield(k) : raise(KeyError, "key not found")
  end
end


HEADER_HEADS = ["ret", "params", "slot", "static", "weak", "constructor", "destructor", "noinline", "used", "section", "always-inline", "unchecked", "system", "user-system"]

# Tokens: "(", ")", and atoms as their raw text. A string keeps its quotes; $"x" and &"x" keep their prefix.
# The tokens of the IR text. The offsets are bytes (getbyte), so the tokens are byte slices: String#[] counts characters,
# which mrbbc's runtime does by scanning the whole text on each call.
def tokenize(text)
  toks = []
  i = 0
  n = text.bytesize
  while i < n
    c = text.getbyte(i)
    if c == 32 || c == 10 || c == 9 || c == 13
      i += 1
    elsif c == 40 || c == 41                      # ( )
      toks << text.byteslice(i, 1)
      i += 1
    elsif c == 34 || ((c == 36 || c == 38) && text.getbyte(i + 1) == 34)   # " or $" or &"
      j = c == 34 ? i + 1 : i + 2
      while true
        raise BadIR, "unterminated string in IR" if j >= n
        break if text.getbyte(j) == 34
        j += text.getbyte(j) == 92 ? 2 : 1
      end
      toks << text.byteslice(i, j + 1 - i)
      i = j + 1
    else
      j = i
      while j < n
        d = text.getbyte(j)
        break if d == 32 || d == 10 || d == 9 || d == 13 || d == 40 || d == 41
        j += 1
      end
      toks << text.byteslice(i, j - i)
      i = j
    end
  end
  toks
end

def parse(toks)
  stack = [[]]
  toks.each do |t|
    if t == "("
      stack.push([])
    elsif t == ")"
      raise BadIR, "unbalanced ')' in IR" if stack.length == 1
      f = stack.pop
      stack.last << f
    else
      stack.last << t
    end
  end
  raise BadIR, "unbalanced '(' in IR" if stack.length != 1
  stack[0]
end

def show(x)
  return x unless x.is_a?(Array)
  "(" + x.map { |y| show(y) }.join(" ") + ")"
end

# show(x) appended to buf: one buffer for the whole form (show copies each nested form's text into every enclosing level).
def show_to(buf, x)
  if x.is_a?(Array)
    buf << "("
    first = true
    x.each do |y|
      buf << " " unless first
      first = false
      show_to(buf, y)
    end
    buf << ")"
  else
    buf << x.to_s
  end
  buf
end

# show(a) == show(b) without building the texts (the atoms are compared as text: a size may be an Integer or its digits).
def same_text?(a, b)
  if a.is_a?(Array)
    return false unless b.is_a?(Array) && a.length == b.length
    i = 0
    while i < a.length
      return false unless same_text?(a[i], b[i])
      i += 1
    end
    true
  else
    !b.is_a?(Array) && (a.equal?(b) || a.to_s == b.to_s)
  end
end

def head(x)
  (x.is_a?(Array) && x[0].is_a?(String)) ? x[0] : nil
end

# The name in a "..." string, $"..." or &"..." atom.
def unq(s)
  s = s[1..-1] if s[0] == "$" || s[0] == "&"
  (s.length >= 2 && s[0] == "\"") ? s[1..-2] : s
end

def count_heads(x, name)
  return 0 unless x.is_a?(Array)
  n = head(x) == name ? 1 : 0
  x.each { |y| n += count_heads(y, name) }
  n
end

def atoms_of(x, out = [])
  if x.is_a?(Array)
    x.each { |y| atoms_of(y, out) }
  else
    out << x
  end
  out
end

def id_number(s)
  return nil unless s.is_a?(String) && s.length > 1 && s[0] == "%"
  k = 1
  while k < s.length
    d = s.getbyte(k)
    return nil if d < 48 || d > 57
    k += 1
  end
  s[1..-1].to_i
end

def max_id(x, m = 0)
  x.each do |y|
    if y.is_a?(Array)
      m = max_id(y, m)
    elsif y.is_a?(String) && y.getbyte(0) == 37 && y.length > 1   # %N: the digits read in place (id_number)
      k = 0
      j = 1
      n = y.length
      while j < n
        d = y.getbyte(j)
        break if d < 48 || d > 57
        k = k * 10 + d - 48
        j += 1
      end
      m = k if j == n && k > m
    end
  end
  m
end

def contains_wgs?(x)
  atoms_of(x).any? { |a| a.is_a?(String) && a.include?("work_group_static") }
end

def copy_form(x)
  x.is_a?(Array) ? x.map { |y| copy_form(y) } : x
end

# Why a function cannot be inlined, or nil when it can.
# Caps on inlining (docs/notes/pathb-ir-passes.md). A callee of more than $inline_max_callee nodes is not inlined, and the
# module is not inlined past $inline_max_growth times its size on entry (each inlined copy is a full copy of the callee, and
# the callees grow with each round). 0 turns a cap off.
$inline_max_callee = 150
$inline_max_growth = 2.0
# --max-plain-growth=F (0: none): past F times its size on entry the module takes in only the callees that are written to be
# inlined, a C++ inline function or an instance of a template ((weak) without the attribute), besides the tiny ones. The functions
# of C are the rest: their copies made SQLite's code a third larger than gcc's and no faster (docs/notes/pathb-ir-passes.md).
$inline_max_plain_growth = 0.0
# --max-caller=N: a caller grows by inlining up to N nodes (its own size plus what it takes in); 0: no limit
$inline_max_caller = 0
# --big-caller=N: a caller over N nodes (its own size plus what it has taken in) takes only tiny callees (--max-tiny) and
# those that must be inlined; 0: no such rule. The back end allocates registers a function at a time, and in a very large
# function every value that lives across the copied body competes for them: Lua's luaV_execute is a third smaller and
# `fib` runs a fifth faster with nothing inlined into it, SQLite's workload 7% (docs/notes/pathb-lto.md, "Large callers").
$inline_big_caller = 0
$inline_imported = nil     # --drop-imported: the names of the copies of other units' functions (-flto=thin)
# --unit-budgets=FILE: the module is several units merged at link time, and FILE says which one each function came from
# ("UNIT<tab>NAME" a line, scripts/pathb-lto-merge.rb --units): the growth budget is then each unit's own. UNIT is a list
# (0,2) for an inline function that several units had: a call of it is a call inside the unit in each of them
$inline_unit_of = nil
$inline_local_only = false # with either: the inliner's first phase, which takes only the calls inside a unit
$inline_cost = :weighted
$inline_tiers = [16, 40]   # --tiers=A,B: callee cost caps of the first rounds; the last round takes --max-callee (empty: one round set)
$inline_tiny = 16   # --max-tiny: a callee this cheap is inlined even past --max-growth (0: none)
$scope_facts = false   # --scope-facts: each inlined body brackets its slots with (life-start) and (life-end), for the stack-slot sharing of the SSA emitter

def node_count(x)
  return 0 unless x.is_a?(Array)
  return 0 if x[0] == "loc"   # a source location (-g) is no code: it must not change what the caps decide
  n = 1
  x.each { |y| n += node_count(y) }
  n
end

# The size of a form for the caps, weighted by what a node costs after code generation (--cost=weighted, the default; --cost=nodes
# counts every node as 1). Declarations, constants, casts and address arithmetic cost nothing (a slot is a frame offset, an
# offset or bitcast folds into an addressing mode); a call costs most (argument moves, the call, the result); a branch, loop
# or switch more than a load or store; a load or store of a local slot costs nothing (promotion makes it a register); any other
# node is 1. The caps stay in the same unit, so a callee that is mostly
# declarations and address arithmetic (a wrapper around one call) counts for what it is.
NODE_WEIGHT = Hash.new(1).merge(
  "function" => 0, "slot" => 0, "params" => 0, "param" => 0, "noalias-ro" => 0, "ret" => 0, "weak" => 0, "const" => 0, "type" => 0,
  "ptr" => 0, "volatile" => 0, "struct" => 0, "array" => 0, "union" => 0, "enum" => 0, "func" => 0,   # type forms
  "block" => 0, "then" => 0, "else" => 0, "body" => 0, "step" => 0, "let" => 0, "eval" => 0, "addr" => 0, "offset" => 0, "bitcast" => 0,
  "sret" => 0, "byval" => 0, "nonnull" => 0, "return" => 0,
  "decl" => 0, "scope-end" => 0, "life-start" => 0, "life-end" => 0, "loc" => 0,
  "call" => 4, "if" => 2, "switch" => 2, "loop" => 3, "break" => 1, "continue" => 1
).freeze

def node_cost(x)
  return 0 unless x.is_a?(Array)
  return node_count(x) if $inline_cost == :nodes
  n = NODE_WEIGHT[x[0]]
  # A load or store of a local slot (an atom $"name") is a register after promotion: free.
  # The EH stack top (@"__curr_eh_stack_entry") too: an inlined body shares its caller's frame.
  n = 0 if (x[0] == "load" || x[0] == "store") && x[2].is_a?(String) && (x[2][0, 2] == "$\"" || x[2] == "@\"__curr_eh_stack_entry\"")
  n = 6 if x[0] == "call" && !(x[2].is_a?(String) && x[2][0, 2] == "&\"")   # an indirect call
  x.each { |y| n += node_cost(y) }
  n
end

# __attribute__((always_inline)) (the function's (always-inline) head): inlined whatever its size and the module's growth.
def always_inline?(fn)
  fn.any? { |f| head(f) == "always-inline" }
end

# The section a function is placed in (__attribute__((section("S"))): the kernel's __init, __head, noinstr), or nil. The body of a
# callee in a section is inlined only into a caller of the same section: into another it would leave its section.
def section_of(fn)
  s = fn.find { |f| head(f) == "section" }
  s && s[1].to_s
end

# A function that does nothing: its statements are the stores of its parameters to their slots and a bare return. noinline does
# not keep it out of line (gcc's IPA drops its unused arguments, and the references they carry: the kernel's
# `static void __init_or_module noinline apply_retpolines(s32 *start, s32 *end) { }` stub names __retpoline_sites, which the
# linker script does not define without CONFIG_RETPOLINE).
def empty_body?(fn)
  fn.drop(2).all? do |f|
    h = head(f)
    HEADER_HEADS.include?(h) || h == "slot" ||
      (h == "store" && f[2].is_a?(String) && f[2].start_with?("$\"")) ||
      (h == "return" && f.length == 1)
  end
end

# The static functions that exactly one reference names in the module (a direct call: gcc's -finline-functions-called-once): inlined
# whatever their size and the module's growth, as the body then exists once, and the constants of the one call site reach it
# (the kernel's `static inline bool __fpu_restore_sig(..., bool ia32_fxstate)`, called with false where the code that sets it is
# compiled out: gcc's constant propagation removes the call of convert_to_fxsr, which this build does not define).
$inline_once = {}
$inline_check = RUBY_ENGINE == "ruby" && ENV["PATHB_IR_OPT_CHECK"] == "1"   # (CRuby) inline_pass checks the facts it keeps against walks
$device_module = false
$sroa_split = false
$sroa_split_objects = true

def count_refs(x, counts)
  if x.is_a?(Array)
    x.each { |y| count_refs(y, counts) }
  elsif x.is_a?(String) && x.length > 2 && x[0] == "&" && x[1] == "\""
    counts[unq(x)] += 1
  end
end

# count_refs keyed by the atom itself (&"name"), which allocates nothing per atom
def count_ref_atoms(x, counts)
  x.each do |y|
    if y.is_a?(Array)
      count_ref_atoms(y, counts)
    elsif y.is_a?(String) && y.length > 2 && y.start_with?("&\"")
      counts[y] += 1
    end
  end
end

# The references of every form (count_refs), summed. cache (an array, by position in forms) keeps each form's own counts
# while the form is the same object: the inliner's rounds count the module again, and most of its functions are unchanged.
def module_ref_counts(forms, cache = nil)
  counts = Hash.new(0)
  forms.each_with_index do |f, i|
    if cache && f.is_a?(Array)
      e = cache[i]
      unless e && e[0].equal?(f)
        own = Hash.new(0)
        count_ref_atoms(f, own)
        e = cache[i] = [f, own]
      end
      e[1].each { |k, v| counts[unq(k)] += v }
    else
      count_refs(f, counts)
    end
  end
  counts
end

# Facts of a function form that the inliner asks for again and again (its node_cost, node_count, asm_needs_constant? and the
# part of its refusal that only the form decides), kept per function name while the name's form is the same object.
$fn_facts = {}

def fn_facts(fn)
  name = fn[1]
  e = $fn_facts[name]
  return e if e && e[0].equal?(fn)
  $fn_facts[name] = [fn, {}]
end

def fn_fact(fn, key)
  h = fn_facts(fn)[1]
  return h[key] if h.key?(key)
  h[key] = yield
end

def fn_cost(fn)
  fn_fact(fn, :cost) { node_cost(fn) }
end

def fn_count(fn)
  fn_fact(fn, :count) { node_count(fn) }
end

def fn_asm_needs_constant?(fn)
  fn_fact(fn, :asm) { asm_needs_constant?(fn) }
end

# --device-module: a callee referred to once, inlined, is dead after it (no other unit reaches it), so its copy does not count
# toward the module's growth (st[:once_nodes], taken off the caller's growth), and it is removed after the rounds
# ($once_inlined, drop_dead_once). A kernel instance, which only its launch wrapper calls, would otherwise use up the budget
# that the helpers it calls need.
$once_inlined = {}

def note_once_inlined(cname, fn, st)
  return unless $device_module && $inline_once[cname]
  st[:once_nodes] = (st[:once_nodes] || 0) + fn_count(fn)
  $once_inlined[cname] = true
end

def drop_dead_once(forms, cache = nil)
  return forms if $once_inlined.empty?
  counts = module_ref_counts(forms, cache)
  forms.reject { |f| head(f) == "function" && $once_inlined[unq(f[1])] && counts[unq(f[1])] == 0 }
end

def find_called_once(forms, cache = nil)
  counts = module_ref_counts(forms, cache)
  $inline_refs = counts   # the policy's feature: how many references the callee has
  once = {}
  forms.each do |f|
    next unless head(f) == "function"
    attrs = f.drop(2).select { |c| c.is_a?(Array) }
    # --device-module: a GPU device image is the whole program of its functions (no other unit calls into it), so a
    # function of external linkage referred to once is called once too (a template kernel's instance, which its launch
    # wrapper calls); the kernels themselves are referred to by no function of the module
    unless $device_module
      next unless attrs.any? { |c| c[0] == "static" && c.length == 1 }
      next if external_root?(f)
    end
    name = unq(f[1])
    once[name] = true if counts[name] == 1
  end
  once
end

# Whether a function has an inline asm operand that only a constant argument makes valid: an immv or symv (the "i" operand of
# `asm goto` in an __always_inline function, as the kernel's _static_cpu_has has, be/nfcxx_ir.c). The function cannot be
# emitted alone (the SSA route refuses it), so it is inlined whatever its size and whatever the module's growth.
def asm_needs_constant?(x)
  return false unless x.is_a?(Array)
  return true if x[0] == "opnd" && (x[1] == "immv" || x[1] == "symv")
  x.any? { |y| asm_needs_constant?(y) }
end

# A callee with a dynamic exception specification, throw(T...) (C++14), is inlined when nothing it lets out can fail the
# specification: its filter (the landing pads of its calls, which call __cxa_call_unexpected for a type that is not allowed)
# would otherwise have to cover the caller's pads, which one ehspec list per function cannot express. So it is inlined only
# when every call it makes is one of these: __cxa_throw of a type of its specification (exact typeinfo), __cxa_allocate_exception,
# a function of the module that cannot let an exception out ($eh_bad: throwing_functions), or a nothrow libc routine; and
# its pads call only __cxa_free_exception and __cxa_call_unexpected (no destructor of a live object runs on a throw, and a
# pad of an unlisted type is never reached). The copy then has no pads or specification: its throws are the caller's, and
# the exception that leaves it is one of the callee's specification, which the caller's handlers see as they would.
# Otherwise (a throw of another type, a rethrow, a call of a throwing function, a destructor run on the way out) it is refused.
$eh_bad = {}       # the functions that can let an exception out (throwing_functions), set by inline_pass
$eh_defs_names = {}   # the functions of the module (inline_pass)

def spec_names(fn)
  types = fn.find { |f| head(f) == "eh-types" }
  spec = fn.find { |f| head(f) == "eh-spec" }
  return nil unless types && spec
  allowed = types.drop(1).map { |t| show(t) }
  names = spec.drop(1).map { |i| i.to_i >= 1 ? allowed[i.to_i - 1] : nil }
  return nil if names.empty? || names.include?(nil)
  names
end

def spec_call_ok?(c, call, in_pad, names)
  return %w[__cxa_free_exception __cxa_call_unexpected].include?(c) if in_pad
  return true if c == "__cxa_allocate_exception" || c == "__cxa_free_exception"
  return call.length >= 5 && names.include?(show(call[4])) if c == "__cxa_throw"
  return !$eh_bad.key?(c) if $eh_defs_names.key?(c)
  nothrow_extern?(c)
end

def spec_calls_ok?(x, in_pad, names)
  return true unless x.is_a?(Array)
  if head(x) == "call"
    return false unless x[2].is_a?(String) && x[2].start_with?("&\"")
    return false unless spec_call_ok?(unq(x[2]), x, in_pad, names)
  end
  x.all? { |y| spec_calls_ok?(y, in_pad || head(x) == "eh-pad", names) }
end

def spec_inlinable?(fn)
  return false if fn.any? { |f| head(f) == "eh-noexcept" }
  names = spec_names(fn)
  return false unless names
  spec_calls_ok?(fn.drop(2), false, names)
end

# A callee with a dynamic exception specification that spec_inlinable? refuses is still inlined, as a copy that keeps its landing
# pads, each with the callee's list (eh-spec-pad; QBE's ehspecpad: the pad's action chain ends with that filter, which the
# personality checks). Its filter precedes the caller's catch clauses. The caller's own filter is the last one of a copy's
# chain (scripts/pathb-ssa.rb, pad_actions and the tail of each pad): a pad of a copy with a list gets it after the clauses of
# the state the copy was entered in, as the caller's own pads do. A call of a module function that is
# still a call in the copy is covered by the copy's pads (its exception is filtered there, as one of the callee's), and a
# function inlined into the copy later gets the same pads. The specification must name its types, and the callee must not be noexcept.
def spec_copyable?(fn)
  return false if fn.any? { |f| head(f) == "eh-noexcept" }
  !spec_names(fn).nil?
end

# The statements of a callee copy without its state markers: the copy's calls get the state of the call site (no tables).
def without_eh_state(x)
  return x unless x.is_a?(Array)
  x.reject { |y| y.is_a?(Array) && head(y) == "eh-state" }.map { |y| without_eh_state(y) }
end

# --device-module: a call that passes the address of one of the caller's slots (a C++ reference to a local: llama.cpp's
# vec_dot_*_q8_1(..., const int &kbx, const int &iqs) and the get_int_b4(x, const int &i32) it calls) may inline a callee
# up to this many times --max-callee. Out of line, or inlined only by the PTX emitter after the scalar replacement, the
# local stays in the frame and each read of it is a load from local memory; inlined here, sroa_function keeps it in a
# register. (A GPU's local memory is far slower than a CPU's stack, so the cap is raised for the device only.)
LOCAL_ARG_CALLEE_FACTOR = 4

def local_address_argument?(call)
  call.drop(3).any? { |a| a.is_a?(String) && a.start_with?("$\"") }
end

# ---- a policy per call (--inline-policy, docs/notes/pathb-ir-passes.md, "A policy per call") ----------------------------------------
# With a policy the caps (--max-callee, --max-growth, the tiers) no longer decide whether a callee that can be inlined is: the policy
# is asked once for each such call. What it is never asked about stays as it was: the structural refusals (constructors, recursion,
# by-value structs, ...), --max-caller, and the calls that are inlined whatever their size (always_inline, a static function called
# once, an asm operand that needs a constant). A hard limit, --policy-max-growth (module nodes over the module's size on entry,
# default 4.0), stops every call that is not one of those, so a policy cannot blow the module up.
#   --inline-policy=always|never|FILE   FILE is a network: "11 H 2", then w1 (H rows of 11), b1 (H), w2 (2 rows of H), b2 (2), all
#                                       numbers; the answer is the larger of two logits (index 1: inline). scripts/uopgen/decide_pathb.rb
#                                       writes it
#   --inline-trace                      each decision on stderr: "inline-trace", key, 1 or 0, the 11 features the policy saw (millionths)
#   --inline-decisions=FILE             lines "key 0|1" (tab separated) that replace the policy's answer for those calls
#   --policy-max-growth=F
# A call's key is "ROUND:CALLER>CALLEE#N": the round of the pass, and the N-th call of CALLEE put to the policy in CALLER's visit of that
# round. A call the policy declines is not put to it again (one decision per call site); the calls a copy brings in are new sites.
$inline_policy = nil
$inline_trace = false
$inline_overrides = {}
$inline_policy_growth = 4.0
$inline_refs = {}
$inline_total0 = 1
$inline_declined = IdentityMap.new   # the call statements the policy declined (the same objects in later rounds)
INLINE_FEATURES = 11

def policy_load(path)
  nums = read_text(path).split
  f = nums[0].to_i
  h = nums[1].to_i
  a = nums[2].to_i
  raise ArgumentError, "--inline-policy: #{path}: the network has #{f} features and #{a} actions, not #{INLINE_FEATURES} and 2" unless f == INLINE_FEATURES && a == 2
  raise ArgumentError, "--inline-policy: #{path}: #{nums.size - 3} numbers, not #{h * f + h + a * h + a}" unless nums.size == 3 + h * f + h + a * h + a
  vals = nums.drop(3).map { |v| v.to_f }
  o = 0
  w1 = Array.new(h) { r = vals[o, f]; o += f; r }
  b1 = vals[o, h]
  o += h
  w2 = Array.new(a) { r = vals[o, h]; o += h; r }
  b2 = vals[o, a]
  { h: h, w1: w1, b1: b1, w2: w2, b2: b2 }
end

def policy_logits(p, micro)
  x = micro.map { |v| v / 1000000.0 }
  h = Array.new(p[:h]) do |j|
    acc = p[:b1][j]
    row = p[:w1][j]
    i = 0
    while i < INLINE_FEATURES
      acc += row[i] * x[i]
      i += 1
    end
    policy_tanh(acc)
  end
  Array.new(2) do |k|
    acc = p[:b2][k]
    row = p[:w2][k]
    j = 0
    while j < p[:h]
      acc += row[j] * h[j]
      j += 1
    end
    acc
  end
end

# log2(1 + v), piecewise linear between the powers of two: the policy's inputs only need a monotone, smooth enough scale, and plain
# arithmetic gives the same bits in CRuby, mruby and the mrbbc build (no Math library is assumed).
def policy_lg(v)
  y = 1.0 + v
  e = 0.0
  while y >= 2.0
    y /= 2.0
    e += 1.0
  end
  e + (y - 1.0)
end

POLICY_LN2 = 0.6931471805599453

# exp(z) for |z| <= 40: z = k ln 2 + r, |r| <= 0.35, the Taylor series of exp(r) (to the 16th term: below 1e-17), scaled by 2^k
def policy_exp(z)
  k = 0
  while z > 0.35
    z -= POLICY_LN2
    k += 1
  end
  while z < -0.35
    z += POLICY_LN2
    k -= 1
  end
  sum = 1.0
  term = 1.0
  n = 1
  while n <= 16
    term = term * z / n
    sum += term
    n += 1
  end
  while k > 0
    sum *= 2.0
    k -= 1
  end
  while k < 0
    sum /= 2.0
    k += 1
  end
  sum
end

def policy_tanh(x)
  return 1.0 if x > 20.0
  return -1.0 if x < -20.0
  e = policy_exp(2.0 * x)
  (e - 1.0) / (e + 1.0)
end

# What the policy sees of a call, about 0..1: the callee's cost and node count, the caller's cost, the module's growth so far,
# the callee's references, whether it has a loop, its calls, the constant arguments, whether a local's address is passed, the round, and
# whether the callee is static.
def inline_features(fn, cname, call, st)
  facts = fn_fact(fn, :policy) { [count_heads(fn, "loop") > 0 ? 1.0 : 0.0, count_heads(fn, "call").to_f, fn.any? { |f| head(f) == "static" && f.length == 1 } ? 1.0 : 0.0] }
  consts = call.drop(3).select { |a| head(a) == "const" }.length.to_f
  growth = st[:ratio] > 8.0 ? 8.0 : st[:ratio]
  consts = 4.0 if consts > 4.0
  x = [policy_lg(fn_cost(fn)) / 12.0, policy_lg(fn_count(fn)) / 12.0, policy_lg(fn_cost(st[:fn])) / 16.0, growth / 8.0,
       policy_lg($inline_refs[cname] || 0) / 10.0, facts[0], policy_lg(facts[1]) / 8.0, consts / 4.0, local_address_argument?(call) ? 1.0 : 0.0,
       st[:rnd].to_f / 4.0, facts[2]]
  # in millionths: the trace shows the policy exactly what it saw, whatever the Ruby's float printing
  x.map { |v| (v * 1000000.0 + 0.5).to_i }
end

# The trace of a decision: key, 1 (inline) or 0, the features in millionths.
def inline_trace_line(key, take, x)
  $stderr.write("inline-trace\t#{key}\t#{take ? 1 : 0}\t#{x.join(",")}\n")
end

# --inline-trace without a policy: what the caps decided at a call they could have inlined (take: 0 at each refusal by size, growth or
# tier, 1 where the call is inlined), so that a policy can be trained on the default's own decisions. The key has the tier's cap.
def inline_note(fn, cname, call, st, take)
  return unless $inline_trace && !$inline_policy
  x = inline_features(fn, cname, call, st)
  st[:pord][cname] = (st[:pord][cname] || 0) + 1
  inline_trace_line("cap#{st[:cap] || "x"}:#{st[:rnd]}:#{unq(st[:fn][1])}>#{cname}##{st[:pord][cname]}", take, x)
end

# Whether to inline this call, and the trace of the decision.
def inline_policy_decide(fn, cname, call, st)
  x = inline_features(fn, cname, call, st)
  st[:pord][cname] = (st[:pord][cname] || 0) + 1
  key = "#{st[:rnd]}:#{unq(st[:fn][1])}>#{cname}##{st[:pord][cname]}"
  forced = $inline_overrides[key]
  take = if forced
           forced == "1"
         elsif $inline_policy == :always
           true
         elsif $inline_policy == :never
           false
         else
           l = policy_logits($inline_policy, x)
           l[1] > l[0]
         end
  inline_trace_line(key, take, x) if $inline_trace
  take
end

# cap_factor: the --max-callee multiple (LOCAL_ARG_CALLEE_FACTOR); skip_cap: the reason without the --max-callee test (a call
# site that passes a local aggregate, slot_arg_call?)
def refusal(fn, name, cap_factor = 1, skip_cap = false)
  return "callee over --max-callee" if !skip_cap && $inline_max_callee > 0 && fn_cost(fn) > $inline_max_callee * cap_factor && !always_inline?(fn) && !$inline_once[name] && !fn_asm_needs_constant?(fn)
  # the rest depends on the form and its name alone
  fn_fact(fn, name) { form_refusal(fn, name) }
end

def form_refusal(fn, name)
  return "ctor/dtor" if fn.any? { |f| head(f) == "constructor" || head(f) == "destructor" }
  # Zero-cost exception tables (docs/notes/pathb-zero-cost-eh.md): a callee with landing pads is inlined with them
  # (eh_inline); a callee with a dynamic exception specification when spec_copyable? (spec_inlinable?: its filter is dropped).
  return "dynamic exception specification" if fn.any? { |f| head(f) == "eh-spec" } && !spec_copyable?(fn)
  return "noinline" if fn.any? { |f| head(f) == "noinline" } && !empty_body?(fn)
  return "weak attr" if fn.any? { |f| head(f) == "weak" && f.length == 2 }   # __attribute__((weak)): another object may define the callee
  params = fn.find { |f| head(f) == "params" }
  if params
    params.drop(1).each do |p|
      return "ellipsis" if head(p) == "ellipsis"
      # A bool parameter is no obstacle: the argument is the front end's converted bool value (0 or 1), so the parameter is the
      # argument (the kernel's helpers with a `bool` flag that callers pass as a constant, such as thp_vma_allowable_order, whose
      # inlined `return false` is what removes the branches that call functions the build does not define).
      return "struct parameter" if head(p) == "param" && head(p[3]) == "struct"
    end
  end
  ret = fn.find { |f| head(f) == "ret" }
  return "struct/array result" if ret && (head(ret[1]) == "struct" || head(ret[1]) == "array")
  body = fn.drop(2)
  # one walk for the atoms and heads that the checks below read
  self_ref = "&\"#{name}\""
  facts = { printf: false, self: false, jumps: 0, rets: 0 }
  scan = lambda do |x|
    h = x[0]
    if h.is_a?(String)
      facts[:frame] = true if h == "retaddr" || h == "frameaddr" || h == "sp"   # the caller's frame is read: the body must stay in its own
      facts[:jumps] += 1 if h == "goto" || h == "label"
      facts[:rets] += 1 if h == "return"
    end
    x.each do |y|
      if y.is_a?(Array)
        scan.call(y)
      elsif y == "&\"printf\""
        facts[:printf] = true
      elsif y == self_ref
        facts[:self] = true
      end
    end
  end
  scan.call(body)
  return "frame address" if facts[:frame]
  return "printf" if facts[:printf]
  return "recursion" if facts[:self] || ($inline_cycles && $inline_cycles[name])
  # goto and label are inlined: expand_call gives each copy's labels a suffix of its own (subst)
  return "work-group static" if fn.any? { |f| head(f) == "slot" && contains_wgs?(f) }
  rets = facts[:rets]
  return nil if rets == 0 || (rets == 1 && head(splice_tail_blocks(body).last) == "return")
  # Early returns: the inlined body is a loop that runs once, and each return breaks out of it (expand_call). A return inside
  # a loop or switch of the callee also sets a done flag, and a test of the flag after each enclosing loop or switch breaks on
  # outwards (early_returns).
  return "early return of a non-scalar" unless ret.nil? || ret[1] == "void" || scalar_size_of(ret[1])
  nil
end

def return_in_loop?(x, inside)
  return false unless x.is_a?(Array)
  return inside if head(x) == "return"
  inside ||= head(x) == "loop" || head(x) == "switch"
  x.any? { |y| return_in_loop?(y, inside) }
end

# The statements with each return replaced by a store of its operand to the result slot (when the call has a destination)
# and a break out of the loop that expand_call puts around an early-returning callee. A return inside a loop or switch of
# the callee (inside) also stores true to the done slot dslot; its break leaves only the innermost loop or switch, so after
# each loop or switch that holds such a return comes (let %T bool (load bool DONE)) (if %T (then (break))), which leaves
# the next one out, up to the one-trip loop. A break or continue of the callee keeps its meaning: the tests are placed after
# the loop or switch, in the statement list that holds it. Returns [form, whether it holds a return inside a loop or switch].
def early_returns(x, rtype, rslot, dslot = nil, st = nil, inside = false)
  return [x, false] unless x.is_a?(Array)
  if head(x) == "return"
    stmts = []
    stmts << ["store", rtype, rslot, x[1]] unless rslot.nil? || x.length < 2
    stmts << ["store", "bool", dslot, ["const", "bool", "1"]] if inside
    stmts << ["break"]
    return [stmts.length == 1 ? stmts[0] : ["block"] + stmts, inside]
  end
  deep = false
  out = []
  x.each do |y|
    nested = head(y) == "loop" || head(y) == "switch"
    y2, d = early_returns(y, rtype, rslot, dslot, st, inside || nested)
    out << y2
    next unless d
    deep = true
    next unless nested
    t = "%#{st[:next]}"
    st[:next] += 1
    out << ["let", t, "bool", ["load", "bool", dslot]]
    out << ["if", t, ["then", ["break"]]]
  end
  [out, deep]
end

def unqualified(t)
  t = t[1] while head(t) == "const" && t.length == 2
  t
end

# The statements with a trailing (block ...) replaced by its statements, repeatedly: a block only groups statements (the ids
# are the function's), so a return at the end of the last block is in tail position.
def splice_tail_blocks(stmts)
  while stmts.length > 0 && head(stmts.last) == "block"
    stmts = stmts[0...-1] + stmts.last.drop(1)
  end
  stmts
end

# The statement a call form is: [dest, dest type, call] or [nil, nil, call], or nil.
def call_statement(s)
  return nil unless s.is_a?(Array)
  if head(s) == "let" && head(s[3]) == "call"
    [s[1], s[2], s[3]]
  elsif head(s) == "eval" && head(s[1]) == "call"
    [nil, nil, s[1]]
  end
end

# Whether nothing in body can throw, by itself: no exception construct but the guard, and no call but of a routine the
# module does not define that never throws. A noexcept function of that kind needs no handler that terminates, inlined or not.
def quiet_leaf?(body)
  return false if atoms_of(body).any? { |a| a.to_s.start_with?("eh-", "throw") && a.to_s != "eh-noexcept" }
  callees = []
  unknown = [false]
  direct_callees(body, callees, unknown)
  !unknown[0] && callees.all? { |c| nothrow_extern?(c) }
end

# The facts of a callee that every call site of it needs: its return, parameters, slots, statements and returned operand.
# Computed once per callee (inline_pass keeps them while the callee is unchanged): a call site used to scan the whole callee.
def callee_info(fn)
  ret = fn.find { |f| head(f) == "ret" }
  params = fn.find { |f| head(f) == "params" }.drop(1)
  body = fn.drop(2)
  slots = body.select { |f| head(f) == "slot" }
  eh_heads = %w[eh-pad eh-types eh-noexcept eh-spec-pad]
  ehty = body.find { |f| head(f) == "eh-types" }
  spec_form = body.find { |f| head(f) == "eh-spec" }
  # spec_inlinable?: the copy has no pads, and its state is the call site's. Otherwise (spec_copyable?) the copy keeps its pads,
  # each with the callee's list (eh-spec-pad; a pad of a nested copy keeps its own list).
  safe = spec_form && spec_inlinable?(fn)
  eh = { pads: body.select { |f| head(f) == "eh-pad" }, types: ehty ? ehty.drop(1) : [],
         noexcept: body.any? { |f| head(f) == "eh-noexcept" } && !quiet_leaf?(body),
         specs: body.select { |f| head(f) == "eh-spec-pad" }.group_by { |f| f[1] }.transform_values { |fs| fs.map { |f| f.drop(2) } },
         own: spec_form && !safe ? spec_form.drop(1) : nil }
  eh = nil if eh[:pads].empty? && !eh[:noexcept] && eh[:types].empty? && eh[:own].nil?
  eh = nil if safe
  stmts = splice_tail_blocks(body.reject { |f| HEADER_HEADS.include?(head(f)) || eh_heads.include?(head(f)) || head(f) == "eh-spec" })
  stmts = without_eh_state(stmts) if safe
  ret_op = nil
  early = count_heads(stmts, "return") > (stmts.length > 0 && head(stmts.last) == "return" ? 1 : 0)
  if !early && stmts.length > 0 && head(stmts.last) == "return"
    ret_op = stmts.last[1]
    stmts = stmts[0...-1]
  end
  { ret: ret, rtext: show(ret[1]), params: params, slots: slots, stmts: stmts, ret_op: ret_op, early: early,
    deep: early && return_in_loop?(stmts, false), eh: eh }
end

# --device-module: a callee over --max-callee (up to SLOT_ARG_MAX_CALLEE), or past --max-growth, is still inlined at a call
# that passes the address of one of the caller's local arrays or structs. Only the inlined copy lets the object be
# scalar-replaced and its accesses indexed by constants: out of line, its address escapes into the call, and the object stays
# in memory (on a GPU, the thread's local memory). llama.cpp's mmq kernels pass their accumulator, `float sum[64]`, to the
# vec_dot of the tile type, a callee of 280 to 560, as nvcc's inliner takes it (LLVM's bonus for an alloca argument). The
# PTX emitter inlines every device call in any case, so the growth past the budget is the IR's, not the code's.
# Only a callee that calls no function over --max-callee itself (as the module came in, $big_callers) is taken: one that does
# is a body of the kernel's size, whose copies multiply what it calls. Flash attention's tile kernel calls
# flash_attn_tile_iter (cost 560-610, with VKQ, KQ_max and KQ_sum) at two places, and the emitter keeps it one call there
# (docs/notes/gpu.md, the 2M-line budget); taken here, the dkq256 unit grew from 12.5M PTX lines to 20M.
SLOT_ARG_MAX_CALLEE = 1000
$big_callers = {}

def big_callers(fns)
  out = {}
  return out if $inline_max_callee <= 0
  costs = {}
  fns.each do |name, f|
    walk = lambda do |x|
      return false unless x.is_a?(Array)
      if x[0] == "call" && x[2].is_a?(String) && x[2].start_with?("&\"") && (g = fns[unq(x[2])]) && !g.equal?(f) &&
         costs.fetch(unq(x[2])) { costs[unq(x[2])] = node_cost(g) } > $inline_max_callee
        return true
      end
      x.any? { |y| walk.call(y) }
    end
    out[name] = true if walk.call(f.drop(2))
  end
  out
end

# --device-module: name => the cost of the function as the module came in, before anything was inlined into it. A helper that
# was small (InstantGS's computeCov2D, of vector operators) is taken at a call that passes an object though the operators
# inlined into it have made it large: they are inlined code either way.
$first_costs = {}

# The call operator of a lambda: the variables it captures by reference are in memory while it is called, all of them, so it is
# inlined up to LOCAL_ARG_CALLEE_FACTOR times --max-callee (as it came in), whatever it calls.
def closure_call?(name)
  name.include?("Ul") && name.include?("E_cl") && ($first_costs[name] || SLOT_ARG_MAX_CALLEE) <= $inline_max_callee * LOCAL_ARG_CALLEE_FACTOR
end

def slot_arg_call?(call, fn, st)
  return false unless $device_module && st[:fn]
  name = unq(fn[1])
  # a lambda's object is a local of a caller, whichever register or slot its address went through
  return true if closure_call?(name)
  small = ($first_costs[name] || SLOT_ARG_MAX_CALLEE) <= $inline_max_callee
  return false unless small || (fn_cost(fn) <= SLOT_ARG_MAX_CALLEE && !$big_callers[name])
  agg = st[:agg_ptrs] ||= fn_fact(st[:fn], :agg) { aggregate_slot_ptrs(st[:fn]) }
  # a struct passed by value or returned is an object in memory on both sides of a call too (InstantGS's helpers take and
  # return float2, float3 and small structs of their own)
  by_value = small || fn_cost(fn) <= $inline_max_callee * LOCAL_ARG_CALLEE_FACTOR
  call.drop(3).any? { |a| a.is_a?(String) ? agg[:slots][a] || agg[:regs][a] : by_value && %w[byval sret].include?(head(a)) }
end

# The caller's slots of an array or struct over 8 bytes ($"name"), and the registers that hold an address into one (a let of
# its bitcast, offset or index, from the slot or such a register).
def aggregate_slot_ptrs(fn)
  slots = {}
  fn.each do |f|
    next unless head(f) == "slot" && f.length >= 4
    slots["$#{f[1]}"] = true if %w[array struct union].include?(head(unqualified(f[2]))) && f[3].to_i > 8
  end
  regs = {}
  walk = lambda do |x|
    return unless x.is_a?(Array)
    if head(x) == "let" && x.length == 4 && %w[bitcast offset index].include?(head(x[3]))
      base = head(x[3]) == "bitcast" ? x[3][2] : x[3][1]
      regs[x[1]] = true if base.is_a?(String) && (slots[base] || regs[base])
    end
    x.each { |y| walk.call(y) }
  end
  walk.call(fn.drop(2))
  { slots: slots, regs: regs }
end

# Replaces one call statement by the callee's statements. Returns [hoisted slots, statements] or nil.
def expand_call(s, fns, st)
  parts = call_statement(s)
  return nil unless parts
  dest, dtype, call = parts
  return nil unless call.length >= 3 && call[2].is_a?(String) && call[2][0, 2] == "&\""
  cname = unq(call[2])
  fn = fns[cname]
  return nil unless fn
  st[:deps] << cname if st[:deps]
  # The reason depends only on the callee's form, so it is computed once per callee (inline_pass clears it when the callee changes).
  reason = st[:rc].fetch(cname) { st[:rc][cname] = refusal(fn, cname, 1, $inline_policy ? true : false) }
  local_arg = $device_module && local_address_argument?(call)
  if reason == "callee over --max-callee" && local_arg
    key = "#{cname}\0local-arg"   # inline_pass drops it with the callee's own entry when the callee changes
    reason = st[:rc].fetch(key) { st[:rc][key] = refusal(fn, cname, LOCAL_ARG_CALLEE_FACTOR) }
  end
  if reason == "callee over --max-callee" && slot_arg_call?(call, fn, st)
    reason = st[:rc].fetch([cname, :slot_arg]) { st[:rc][[cname, :slot_arg]] = refusal(fn, cname, 1, true) }
  end
  inline_note(fn, cname, call, st, false) if reason == "callee over --max-callee"
  if reason
    st[:refused][reason] = (st[:refused][reason] || 0) + 1
    return nil
  end
  csec = fn_fact(fn, :section) { section_of(fn) }
  if csec && csec != st[:section]
    st[:refused]["section"] = (st[:refused]["section"] || 0) + 1
    return nil
  end
  # A caller that has taken in its limit inlines nothing more: one setup function (ggml_vk_load_shaders, 14 MB of IL) must not
  # absorb a module's worth of copies, since QBE's memory grows with the size of a function.
  if $inline_max_caller > 0
    if st[:caller_size] + fn_cost(fn) > $inline_max_caller
      st[:refused]["caller over --max-caller"] = (st[:refused]["caller over --max-caller"] || 0) + 1
      return nil
    end
  end
  if $inline_local_only && inline_unit(cname) != st[:unit] && inline_unit(cname) != "*"
    st[:refused]["another unit's: after the unit's own calls"] = (st[:refused]["another unit's: after the unit's own calls"] || 0) + 1
    return nil
  end
  if !$inline_policy && $inline_big_caller > 0 && st[:caller_size] > $inline_big_caller && fn_cost(fn) > $inline_tiny &&
     !always_inline?(fn) && !fn_asm_needs_constant?(fn) && !local_arg && !slot_arg_call?(call, fn, st)
    inline_note(fn, cname, call, st, false)
    st[:refused]["caller over --big-caller"] = (st[:refused]["caller over --big-caller"] || 0) + 1
    return nil
  end
  st[:caller_size] += fn_cost(fn) if $inline_max_caller > 0 || $inline_big_caller > 0
  # Past the module's growth budget only a tiny callee is inlined (an accessor or wrapper: its call costs about what its body does),
  # and on a device one that takes the address of a local (LOCAL_ARG_CALLEE_FACTOR): a unit of many kernel instances, mmvq's
  # 455, uses the budget up before the last ones are reached.
  if !$inline_policy && (st[:over] == :plain ? !inline_linkage?(fn) : st[:over]) && $inline_tiny > 0 && fn_cost(fn) > $inline_tiny && !always_inline?(fn) && !$inline_once[cname] && !fn_asm_needs_constant?(fn) && !local_arg && !slot_arg_call?(call, fn, st)
    inline_note(fn, cname, call, st, false)
    st[:refused]["module over --max-growth"] = (st[:refused]["module over --max-growth"] || 0) + 1
    return nil
  end
  # A tier of the pass takes only callees up to its cap: the small ones are inlined everywhere before the budget goes to big ones.
  if !$inline_policy && st[:cap] && fn_cost(fn) > st[:cap]
    inline_note(fn, cname, call, st, false)
    return nil
  end
  info = st[:ic].fetch(cname) { st[:ic][cname] = callee_info(fn) }
  # (A copy with its own filter under a caller with a specification of its own (eh[:filtered]) is inlined too: the caller's
  # filter is the last of the chains of the copy's pads, and a pad that has no list of its own gets it from QBE.)
  rtype = info[:ret][1]
  return nil unless show(call[1]) == info[:rtext]
  return nil if dest && rtype == "void"
  params = info[:params]
  args = call.drop(3)
  return nil unless params.length == args.length

  if $inline_policy && !(always_inline?(fn) || $inline_once[cname] || fn_asm_needs_constant?(fn))
    return nil if $inline_declined[s]   # a call the policy declined stays a call: one decision per call site
    if st[:ratio] > $inline_policy_growth
      st[:refused]["module over --policy-max-growth"] = (st[:refused]["module over --policy-max-growth"] || 0) + 1
      return nil
    end
    unless inline_policy_decide(fn, cname, call, st)
      $inline_declined[s] = true
      st[:refused]["policy"] = (st[:refused]["policy"] || 0) + 1
      return nil
    end
  end

  inline_note(fn, cname, call, st, true)
  st[:k] += 1
  k = st[:k]
  map = { label_k: k }
  # A byval parameter is the address of the callee's own copy of the argument object: a slot of the caller that holds the copy
  # (the size and alignment come from the parameter's form, be/nfcxx_ir.c), made by a copy from the argument's address.
  byval_pre = []
  byval_slots = []
  params.each_with_index do |p, i|
    # A class result EDG lowered into the first parameter (AArch64, marked (hidden-result)): its call passes (hidden-dest ...) and
    # goes through a thunk that takes the object in x8 (scripts/pathb-ssa-qbe.rb). Not inlined: the binding below does not know it.
    # Nor one that takes GCC's static chain in a register of its own (be/nfcxx_nested_ir.h): only a trampoline calls it.
    return nil if p.drop(4).any? { |x| head(x) == "hidden-result" || head(x) == "static-chain" }
    if head(p) == "sret"
      # the result object of a struct-returning callee: the call passes (sret TYPE ADDR), and the callee's stores go to ADDR
      # (the caller copies the result from there after the call, as before the inline)
      return nil unless head(args[i]) == "sret"
      map[p[1]] = args[i][2]
    elsif head(p[3]) == "byval"
      bt = p[3][1]
      bsize = p[3][2]
      balign = p[3][3]
      # the parameter's position makes the name unique: parameters are named by the front end and two of them can share a name
      # (unnamed temporaries are "tmp"), and two slots of one name would share their storage
      name = "\"#{unq(p[2])}.byval#{i}.i#{k}\""
      arg = args[i]
      arg = arg[2] if head(arg) == "byval"   # the call passes (byval TYPE TMP): TMP is the argument's address
      map[p[1]] = "%#{st[:next]}"
      st[:next] += 1
      byval_slots << ["slot", name, bt, bsize, balign]
      byval_pre << ["let", map[p[1]], ["ptr", bt], ["offset", "$#{name}", "0"]]
      byval_pre << ["copy", bsize, "$#{name}", arg, balign]
    else
      map[p[1]] = args[i]
    end
  end
  slots = info[:slots]
  slots.each { |sl| map["$#{sl[1]}"] = "$\"#{unq(sl[1])}.i#{k}\"" }
  hoisted = slots.map { |sl| ["slot", "\"#{unq(sl[1])}.i#{k}\""] + sl.drop(2) } + byval_slots
  stmts = info[:stmts]
  ret_op = info[:ret_op]
  if info[:early]
    # (loop (body STMTS... (break)) (step)): each return stores its operand to the result slot and breaks (early_returns).
    # The slots are inl.ret and inl.done: a callee's own local named ret or done is ret.iK or done.iK in the copy.
    rslot = nil
    if dest
      rt = unqualified(rtype)
      size = scalar_size_of(rt).to_s
      rslot = "$\"inl.ret.i#{k}\""
      hoisted_ret = [["slot", "\"inl.ret.i#{k}\"", rt, size, size]]
    end
    pre = byval_pre
    dslot = nil
    if info[:deep]
      # the done flag of the returns inside loops or switches (early_returns); false on each entry
      dslot = "$\"inl.done.i#{k}\""
      hoisted += [["slot", "\"inl.done.i#{k}\"", "bool", "1", "1"]]
      pre += [["store", "bool", dslot, ["const", "bool", "0"]]]
    end
    body = early_returns(stmts.map { |x| subst(x, map, st) }, rt, rslot, dslot, st)[0]
    out = pre + [["loop", ["body"] + body + [["break"]], ["step"]]]
    out << ["let", dest, dtype, ["load", rt, rslot]] if dest
    hoisted += hoisted_ret if dest
    out = eh_inline(info[:eh], out, map, st, k, hoisted) if info[:eh]
    st[:inlined] += 1
    note_once_inlined(cname, fn, st)
    st[:attr_from] << cname if st[:attrs].key?(cname)
    return [hoisted, scope_slots(hoisted, out)]
  end
  return nil if dest && ret_op.nil?
  out = byval_pre + stmts.map { |x| subst(x, map, st) }
  out << ["let", dest, dtype, subst(ret_op, map, st)] if dest
  out = eh_inline(info[:eh], out, map, st, k, hoisted) if info[:eh]
  st[:inlined] += 1
  note_once_inlined(cname, fn, st)
  st[:attr_from] << cname if st[:attrs].key?(cname)
  [hoisted, scope_slots(hoisted, out)]
end

# A callee with exception tables (docs/notes/pathb-zero-cost-eh.md), inlined as copy K: its landing pads become the
# caller's (renumbered after the caller's), its catch types join the caller's table (eh-tid operands renumbered), and
# the copy is bracketed by (eh-inline-begin K) and (eh-inline-end K). The callee's state 0 is the state the copy was
# entered in (eh-state-outer K), or for a noexcept callee a pad that calls std::terminate. A callee pad's resume goes on
# into the pad of that state (eh-resume-outer K EXC, after it hands the caller's slots the exception and the selector);
# scripts/pathb-ssa.rb resolves the states along the control flow. Returns the copy's statements; the pads and the type
# table are the caller's (st[:eh]), written by inline_pass.
def eh_inline(eh, out, map, st, k, hoisted)
  ce = st[:eh]
  tidmap = {}
  eh[:types].each_with_index do |t, i|
    j = ce[:types].index { |u| show(u) == show(t) }
    unless j
      ce[:types] << t
      j = ce[:types].size - 1
    end
    tidmap[(i + 1).to_s] = (j + 1).to_s
  end
  pmap = {}
  eh[:pads].each { |p| pmap[p[1]] = (ce[:next_pad] += 1).to_s }
  kk = k.to_s
  zero = ["eh-state-outer", kk]
  if eh[:noexcept]
    # A terminate pad catches everything (catch (...), the caller's type table's "0"): the caller's own specification, which
    # the pads of a filtered caller end with, is then never checked for an exception that leaves a noexcept copy.
    t = (ce[:next_pad] += 1).to_s
    lbl = "\"eh.t.#{kk}\""
    ce[:pads] << ["eh-pad", t, "1", [catch_all_tid(ce)], ["goto", lbl], ["label", lbl], ["eval", ["call", "void", "&\"_ZSt9terminatev\""]],
                  ["unreachable"]]
    zero = ["eh-state", t]
  elsif ce[:filtered]
    catch_all_tid(ce)   # the copy's pads that end in a terminate state (scripts/pathb-ssa.rb) take it before the caller's filter
  end
  sel = map["$\"eh.sel\""]
  eh[:pads].each do |p|
    q = subst(p, map, st)   # labels, registers and slots of the copy
    own = head(q[4]) == "eh-outer"
    stmts = eh_renumber(q[(own ? 5 : 4)..], pmap, tidmap, zero)
    unless own
      ce[:need_slots] = true
      stmts = eh_resumes(stmts, kk, sel, st)
    end
    outer = own ? eh_renumber(q[4], pmap, tidmap, zero) : ["eh-outer", kk]
    ce[:pads] << ["eh-pad", pmap[p[1]], q[2], q[3].map { |x| tidmap.fetch(x, x) }, outer, *stmts]
    # the pad's filters, in the order of its chain: the lists of the nested copies it has, then the callee's own (the callee has
    # a specification), which the states outside the callee follow
    ((eh[:specs][p[1]] || []) + (eh[:own] ? [eh[:own]] : [])).each do |ids|
      ce[:spec_pads] << ["eh-spec-pad", pmap[p[1]], *ids.map { |x| tidmap.fetch(x, x) }]
    end
  end
  ce[:changed] = true
  body = eh_renumber(out, pmap, tidmap, zero)
  [["eh-inline-begin", kk]] + (eh[:noexcept] ? [zero] : []) + body + [["eh-inline-end", kk]]
end

# The caller's type id of catch (...) (the "0" of its type table), added when there is none.
def catch_all_tid(ce)
  j = ce[:types].index("0")
  unless j
    ce[:types] << "0"
    j = ce[:types].size - 1
  end
  (j + 1).to_s
end

# The callee's states, pad numbers and type ids in the caller's numbering
def eh_renumber(x, pmap, tidmap, zero)
  return x unless x.is_a?(Array)
  if head(x) == "eh-state"
    return copy_form(zero) if x[1] == "0"
    return ["eh-state", pmap.fetch(x[1]) { raise "eh-state #{x[1]}: no such pad" }]
  end
  return ["eh-tid", tidmap.fetch(x[1], x[1])] if head(x) == "eh-tid"
  # a copy inlined into the callee before: its number gets this copy's (two copies of the callee keep theirs apart)
  if %w[eh-inline-begin eh-inline-end eh-state-outer eh-resume-outer eh-outer].include?(head(x))
    return [x[0], "#{x[1]}_#{zero[-1]}"] + x.drop(2).map { |y| eh_renumber(y, pmap, tidmap, zero) }
  end
  x.map { |y| eh_renumber(y, pmap, tidmap, zero) }
end

# A callee pad's (eh-resume EXC): (eh-resume-outer K EXC SEL), the exception and the copy's selector. Where they go is
# the SSA builder's: the slots the stub of the pad of the state copy K was entered in stores to (that pad may be another
# copy's, whose slots are that copy's: a callee inlined into an inlined body).
def eh_resumes(list, kk, sel, st)
  out = []
  list.each do |y|
    if head(y) == "eh-resume"
      if sel
        r = "%#{st[:next]}"   # a let, not a load inside the form: the SSA builder promotes a slot's lets
        st[:next] += 1
        out << ["let", r, "long", ["load", "long", sel]]
        out << ["eh-resume-outer", kk, y[1], r]
      else
        out << ["eh-resume-outer", kk, y[1]]
      end
      next
    elsif y.is_a?(Array)
      out << eh_resumes(y, kk, sel, st)
    else
      out << y
    end
  end
  out
end

# --scope-facts: the slots of an inlined body live exactly as long as its statements (the callee's frame), so the copy is bracketed by
# (life-start $"x") before and (life-end $"x") after, for each slot it hoists. The SSA emitter (scripts/pathb-ssa-qbe.rb) lays out
# slots whose lifetimes never overlap at one address: two inlined calls one after the other share a frame, as two calls do.
# (Not decl and scope-end, a source scope's facts for AddressSanitizer: the e-graph pass counts a slot named by those as escaping.)
def scope_slots(hoisted, out)
  return out if !$scope_facts || hoisted.empty?
  hoisted.map { |h| ["life-start", "$" + h[1]] } + out + hoisted.reverse.map { |h| ["life-end", "$" + h[1]] }
end

# The callee's form with its parameters, slots and fresh ids substituted.
def subst(x, map, st)
  if x.is_a?(Array)
    # a label and the goto, asm goto label of it: the name gets the copy's suffix, so two copies (or the caller) never share one
    if (x[0] == "label" || x[0] == "goto") && x.length == 2 && x[1].is_a?(String) && x[1][0] == "\"" && map.key?(:label_k)
      return [x[0], "\"#{unq(x[1])}.i#{map[:label_k]}\""]
    end
    # the (label NAME) operands of an asm-block are the names its template uses (%l[NAME]): they keep their spelling, and the
    # (goto) after the block is what jumps
    return x.map { |y| x[0] == "asm-block" && y.is_a?(Array) && y[0] == "label" ? copy_form(y) : subst(y, map, st) } if x[0] == "asm-block"
    return x.map { |y| subst(y, map, st) }
  end
  return copy_form(map[x]) if map.key?(x)
  if id_number(x)
    map[x] = "%#{st[:next]}"
    st[:next] += 1
    return map[x]
  end
  x
end

# The list with its call statements expanded (expand_call), at any depth. A list in which nothing is expanded is returned as
# it is (the same object), so the unchanged parts of a function are shared with its rewritten form, not copied.
# node_count, node_cost and count_ref_atoms of x in one walk: the count and the cost are added to $piece_count and
# $piece_cost, the references to refs. (Globals, not a result: no allocation per node.)
$piece_count = 0
$piece_cost = 0
def piece_facts(x, refs)
  h = x[0]
  unless h == "loc"   # (a location is no node and costs nothing; it names no function)
    $piece_count += 1
    if $inline_cost != :nodes
      n = NODE_WEIGHT[h]
      n = 0 if (h == "load" || h == "store") && x[2].is_a?(String) && (x[2][0, 2] == "$\"" || x[2] == "@\"__curr_eh_stack_entry\"")
      n = 6 if h == "call" && !(x[2].is_a?(String) && x[2][0, 2] == "&\"")   # an indirect call
      $piece_cost += n
    end
  end
  x.each do |y|
    if y.is_a?(Array)
      if h == "loc" then count_ref_atoms(y, refs)
      else piece_facts(y, refs)
      end
    elsif y.is_a?(String) && y.length > 2 && y.start_with?("&\"")
      refs[y] += 1
    end
  end
end

# The statements that hold no statement: rewrite does not look inside one (most of a function's nodes are their operands and
# types). A call statement is a let or an eval itself, never something inside one.
INLINE_LEAF = { "let" => true, "eval" => true, "store" => true, "slot" => true, "life-start" => true, "life-end" => true,
                "params" => true, "ret" => true, "loc" => true, "return" => true }.freeze

def rewrite(list, fns, st)
  out = nil
  i = 0
  n = list.length
  while i < n
    s = list[i]
    if s.is_a?(Array)
      # only a let or an eval is a call statement (call_statement)
      h = s[0]
      exp = h == "let" || h == "eval" ? expand_call(s, fns, st) : nil
      if exp
        out ||= list[0, i]
        st[:hoist].concat(exp[0])
        out.concat(exp[1])
        # the caller's node_count grows by the copy's nodes less the call's (inline_pass sums it, instead of a walk of the
        # rewritten function)
        if st[:grown]
          # ... and its cost and its references to functions change by the same pieces (inline_pass keeps both facts of
          # the rewritten function from them). One walk of the copy gives the three (piece_facts).
          gone = Hash.new(0)
          $piece_count = 0
          $piece_cost = 0
          piece_facts(s, gone)
          d = -$piece_count
          dc = -($inline_cost == :nodes ? $piece_count : $piece_cost)
          refs = st[:refs]
          gone.each { |k, v| refs[k] -= v }
          $piece_count = 0
          $piece_cost = 0
          exp[1].each { |y| piece_facts(y, refs) }
          st[:grown] += d + $piece_count
          st[:cost_grown] += dc + ($inline_cost == :nodes ? $piece_count : $piece_cost)
        end
      elsif INLINE_LEAF[h]
        out << s if out
      else
        r = rewrite(s, fns, st)
        if out
          out << r
        elsif !r.equal?(s)
          out = list[0, i]
          out << r
        end
      end
    elsif out
      out << s
    end
    i += 1
  end
  out || list
end

# The caller's exception tables after its inlining: its type table, the inlined pads after its own, and its pad slots
# (the inlined pads hand it the exception there).
def eh_write_back(children, st)
  ce = st[:eh]
  children = children.reject { |x| head(x) == "eh-types" }
  if ce[:need_slots]
    names = children.select { |x| head(x) == "slot" }.map { |x| x[1] } + st[:hoist].map { |x| x[1] }
    st[:hoist] << ["slot", "\"eh.exc\"", ["ptr", "void"], "8", "8"] unless names.include?("\"eh.exc\"")
    st[:hoist] << ["slot", "\"eh.sel\"", "long", "8", "8"] unless names.include?("\"eh.sel\"")
  end
  idx = children.index { |x| !(HEADER_HEADS.include?(head(x)) || head(x) == "ret" || head(x) == "params") } || children.size
  children = children[0...idx] + (ce[:types].empty? ? [] : [["eh-types", *ce[:types]]]) + children[idx..]
  children + ce[:pads] + ce[:spec_pads]
end

# Hoisted slots go after the header (ret, params and the caller's own slots).
def insert_slots(children, slots)
  return children if slots.empty?
  idx = -1
  children.each_with_index { |f, i| idx = i if HEADER_HEADS.include?(head(f)) || head(f) == "ret" || head(f) == "params" }
  children[0, idx + 1] + slots + children[(idx + 1)..-1]
end

# Whether x holds a call statement (call_statement) whose callee is a function of the module: the statements rewrite may expand.
def calls_module_function?(x, fns)
  return false unless x.is_a?(Array)
  parts = call_statement(x)
  if parts
    c = parts[2]
    return true if c.length >= 3 && c[2].is_a?(String) && c[2][0, 2] == "&\"" && fns.key?(unq(c[2]))
  end
  x.any? { |y| calls_module_function?(y, fns) }
end

# The facts each round of inline_pass reads of the forms changed since the last round: their references (ref_cache, as
# module_ref_counts keeps them), whether a function calls a function of the module (calls), its largest id (ids), and its
# fn_facts as a callee. Computed when first read (this script is serial); scripts/pathb-ir-opt-par.rb computes them on forked
# workers here.
def inline_prefetch(_forms, _fns, _ref_cache, _calls, _ids); end

# The facts inline_prefetch computes for a form f at position i of forms: [i, its references (count_ref_atoms), whether it
# calls a function of fns, its largest id, its node_cost, asm_needs_constant?, form_refusal and aggregate_slot_ptrs] (all but
# the references for a function only).
def inline_form_facts(f, i, fns)
  refs = Hash.new(0)
  count_ref_atoms(f, refs)
  return [i, refs] unless head(f) == "function"
  c = calls_module_function?(f, fns)
  [i, refs, c, c ? max_id(f) : nil, node_cost(f), asm_needs_constant?(f), form_refusal(f, unq(f[1])),
   c && $device_module ? aggregate_slot_ptrs(f) : nil]
end

# Stores inline_form_facts r of forms[r[0]] in the caches of inline_pass.
def inline_store_facts(forms, r, ref_cache, calls, ids)
  f = forms[r[0]]
  ref_cache[r[0]] = [f, r[1]]
  return if r.size == 2
  calls[f] = r[2]
  ids[f] = r[3] if r[3]
  h = fn_facts(f)[1]
  h[:cost] = r[4]
  h[:asm] = r[5]
  h[unq(f[1])] = r[6]
  h[:agg] = r[7] if r[7]
end

# A C++ inline function or an instance of a template: (weak), which with an operand is the attribute (--max-plain-growth)
def inline_linkage?(fn)
  fn.any? { |x| head(x) == "weak" && x.length == 1 }
end

# Whether a visit of a caller by inline_pass would inline nothing again, as its last visit (memo: [form, cap, over, deps, copy
# counter advance, refusal counts]). What expand_call decides for a call depends on the caller's form, the round's tier cap,
# whether the module is over its growth budget, and for each callee the callee's form and whether it is called once: when none
# of these has changed, every call is refused again, at the same point.
def inline_noop?(memo, f, cap, over, fns)
  return false unless memo[0].equal?(f) && memo[1] == cap && memo[2] == over
  memo[3].all? { |c, g, once| fns[c].equal?(g) && $inline_once[c] == once }
end

# The unit a function belongs to (--unit-budgets), "*" for one that several units have, or "" for the copy of another unit's
# (--drop-imported)
def inline_unit(name)
  return "" if $inline_imported && $inline_imported[name]
  u = $inline_unit_of && $inline_unit_of[name] || "*"
  u.include?(",") ? "*" : u
end

# The functions of the module that are in a call cycle (name => true): a function is in one when it is reachable from its
# own callees. Inlining a member of a cycle into another never ends: a recursive-descent parser whose
# parse_ternary reaches itself through parse_unary grew to 53 MB of IR in one function at --max-depth.
def cycle_functions(fns)
  by_ref = {}
  fns.each_key { |name| by_ref["&\"#{name}\""] = name }
  refs = {}
  fns.each do |name, fn|
    found = {}
    stack = [fn]
    until stack.empty?
      x = stack.pop
      # a direct call only: an address that is only taken (a callback a function registers) is not a call of it
      callee = x[0] == "call" && by_ref[x[2]]
      found[callee] = true if callee
      x.each { |y| stack << y if y.is_a?(Array) }
    end
    refs[name] = found.keys
  end
  # Tarjan's strongly connected components, with its own stack (call chains are long)
  index = {}
  low = {}
  path = []
  on_path = {}
  cycle = {}
  refs.each_key do |root|
    next if index[root]
    work = [[root, 0]]
    index[root] = low[root] = index.size
    path << root
    on_path[root] = true
    until work.empty?
      frame = work.last
      v = frame[0]
      w = refs[v][frame[1]]
      if w
        frame[1] += 1
        if !index[w]
          index[w] = low[w] = index.size
          path << w
          on_path[w] = true
          work << [w, 0]
        elsif on_path[w] && index[w] < low[v]
          low[v] = index[w]
        end
        next
      end
      work.pop
      low[work.last[0]] = low[v] if !work.empty? && low[v] < low[work.last[0]]
      next unless low[v] == index[v]
      members = []
      loop do
        m = path.pop
        on_path.delete(m)
        members << m
        break if m == v
      end
      members.each { |m| cycle[m] = true } if members.size > 1 || refs[v].include?(v)
    end
  end
  cycle
end

def inline_pass(forms, max_depth, report)
  fns = {}
  forms.each { |f| fns[unq(f[1])] = f if head(f) == "function" }
  $inline_cycles = cycle_functions(fns)
  $eh_defs_names = fns
  $eh_bad = forms.any? { |f| head(f) == "function" && f.any? { |x| head(x) == "eh-spec" } } ? throwing_functions(forms) : {}
  $big_callers = $device_module ? big_callers(fns) : {}
  $first_costs = {}
  fns.each { |name, f| $first_costs[name] = node_cost(f) } if $device_module
  # before the unit's own memcpy, a loop of bytes, is inlined
  $struct_aligns = {}
  forms.each { |f| collect_struct_aligns(f) } if $device_module
  forms.each { |f| f.replace(memcpy_to_copy(f)) if head(f) == "function" } if $device_module
  refused = {}
  inlined = 0
  counter = { k: 0 }
  reasons = {}   # callee name -> refusal reason (nil: inlinable); see expand_call
  infos = {}     # callee name -> callee_info; dropped with the reason when the callee changes
  # A function's [[sycl::reqd_sub_group_size(N)]] is a top-level sycl-kernel-attr form that the emitter reads for the functions a
  # kernel reaches. A callee that carries one is inlined into its caller, so the caller gets the same attr (else the kernel
  # that reaches the caller alone takes the default sub-group size).
  attrs = {}     # function name -> its sycl-kernel-attr form (with a reqd-sub-group-size)
  forms.each { |f| attrs[unq(f[1])] = f if head(f) == "sycl-kernel-attr" && f.drop(2).any? { |a| head(a) == "reqd-sub-group-size" } }
  extra = []     # attr forms for callers, appended after the functions
  # Per function form (by identity, so a rewritten function starts afresh): its largest id, and whether it has a call statement
  # of a function of the module at all (a function without one is never changed and counts no refusal, so its walk is skipped).
  ids = IdentityMap.new
  calls = IdentityMap.new
  ref_cache = []   # each form's references while it is unchanged (module_ref_counts)
  noop = {}        # function name -> its last visit that inlined nothing (inline_noop?)
  # PATHB_IR_OPT_CALLEES lists the reasons of the last round's visits: each visit is made then
  remember_noops = !(report && ENV["PATHB_IR_OPT_CALLEES"]) && !$inline_policy && !$inline_trace   # a policy's answers depend on the growth so far; a trace has every visit
  # node_count(forms), with each function's count kept (fn_count)
  # (--drop-imported: the copies of other units' functions are not this unit's size, and nothing is inlined into them)
  imported = $inline_imported
  total = 1
  forms.each do |f|
    if head(f) == "function"
      total += fn_count(f) unless imported && imported[unq(f[1])]
    else
      total += node_count(f)
    end
  end
  # the budget bounds the size of the IR (every node), the callee cap weighs the code
  budget = $inline_max_growth > 0 ? total * $inline_max_growth : nil
  # --unit-budgets: the size of each unit's functions, now and as it may become
  unit_total = nil
  unit_budget = {}
  if $inline_unit_of && budget
    unit_total = Hash.new(0)
    # (a function that several units have is a part of each one's size, as when the units are compiled alone)
    forms.each do |f|
      next unless head(f) == "function"
      name = unq(f[1])
      unit_total[inline_unit(name)] += fn_count(f)
      $inline_unit_of[name].split(",").each { |u| unit_total[u] += fn_count(f) } if inline_unit(name) == "*" && $inline_unit_of[name]
    end
    unit_total.each { |u, n| unit_budget[u] = n * $inline_max_growth }
  end
  $inline_total0 = total
  $inline_declined = IdentityMap.new
  caps = $inline_policy ? [nil] : $inline_tiers.select { |c| c > 0 && ($inline_max_callee <= 0 || c < $inline_max_callee) } + [nil]
  # --drop-imported, --unit-budgets: each unit's own calls first, every tier of them, then the calls that cross units with
  # what is left of the budget. In one go the small functions of other units went first and used the budget up: Lua's
  # auxsort took twenty copies of lua_geti and lua_seti, and not its own sort_comp, which it has when compiled alone.
  phased = !imported.nil? || !$inline_unit_of.nil?
  (phased ? [true, false] : [false]).each do |local_only|
  $inline_local_only = local_only
  if phased
    noop.clear
    $inline_declined = IdentityMap.new
  end
  caps.each do |cap|
  max_depth.times do |rnd|
    round = 0
    inline_prefetch(forms, fns, ref_cache, calls, ids)
    $inline_once = find_called_once(forms, ref_cache)   # a round's inlining can add call sites: counted again each round
    reasons.clear
    forms.each_with_index do |f, i|
      next unless head(f) == "function"
      next unless calls.fetch(f) { calls[f] = calls_module_function?(f, fns) }
      next if imported && imported[unq(f[1])]
      unit = phased ? inline_unit(unq(f[1])) : nil
      over = budget && total > budget
      over = unit_total[unit] > unit_budget[unit] if unit_total
      over = :plain if !over && $inline_max_plain_growth > 0 && total > $inline_total0 * $inline_max_plain_growth
      over = false if $inline_policy   # the policy's hard limit (--policy-max-growth) replaces the budget
      if over == true && $inline_tiny <= 0
        refused["module over --max-growth"] = (refused["module over --max-growth"] || 0) + 1
        next
      end
      name = unq(f[1])
      # a visit that inlined nothing is made again only when something it read has changed (inline_noop?): its effects on the
      # copy counter and the refusal counts are replayed instead
      memo = noop[name]
      if memo && inline_noop?(memo, f, cap, over, fns)
        counter[:k] += memo[4]
        memo[5].each { |r, n| refused[r] = (refused[r] || 0) + n }
        next
      end
      ehty = f.find { |x| head(x) == "eh-types" }
      own_refused = {}
      st = { fn: f, next: ids.fetch(f) { ids[f] = max_id(f) } + 1, k: counter[:k], hoist: [], inlined: 0, caller_size: $inline_max_caller > 0 || $inline_big_caller > 0 ? fn_cost(f) : 0, refused: own_refused, rc: reasons,
             ic: infos, attrs: attrs, attr_from: [], over: over, cap: cap, section: section_of(f), deps: [], grown: 0,
             cost_grown: 0, refs: Hash.new(0), unit: unit,
             ratio: total.to_f / $inline_total0, rnd: rnd, pord: {},
             eh: { types: ehty ? ehty.drop(1) : [], pads: [], spec_pads: [], changed: false, need_slots: false,
                   filtered: f.any? { |x| head(x) == "eh-spec" },
                   next_pad: f.select { |x| head(x) == "eh-pad" }.map { |x| x[1].to_i }.max || 0 } }
      children = rewrite(f.drop(2), fns, st)
      # what eh_write_back takes out of the function and puts into it, for the facts below: the eh-types form goes and a
      # new one comes, and the pads of the copies are appended (the slots it adds are in st[:hoist])
      eh_out = []
      eh_in = []
      if st[:eh][:changed]
        eh_out = children.select { |x| head(x) == "eh-types" }
        children = eh_write_back(children, st)
        eh_in << ["eh-types", *st[:eh][:types]] unless st[:eh][:types].empty?
        eh_in.concat(st[:eh][:pads])
        eh_in.concat(st[:eh][:spec_pads])
      end
      own_refused.each { |r, n| refused[r] = (refused[r] || 0) + n }
      if st[:inlined] == 0
        if remember_noops
          deps = st[:deps].uniq.map { |c| [c, fns[c], $inline_once[c]] }
          noop[name] = [f, cap, over, deps, st[:k] - counter[:k], own_refused]
        end
        counter[:k] = st[:k]
        next
      end
      counter[:k] = st[:k]
      round += st[:inlined]
      before = fn_count(f)
      forms[i] = ["function", f[1]] + insert_slots(children, st[:hoist])
      # its node_count: the caller's, what the copies added (st[:grown]) and the hoisted slots; a walk when the exception
      # tables were rewritten (eh_write_back)
      # The facts of the rewritten function, from the pieces that changed instead of a walk of it: its node_count is the
      # caller's, what the copies added (st[:grown]), the hoisted slots and the exception forms (eh_in, eh_out); its cost
      # the same way, when the old form's is known (node_cost adds up over the nodes as node_count does); and its
      # references to functions (module_ref_counts): the old form's, less the calls that went, plus what the pieces name.
      # PATHB_IR_OPT_CHECK=1 compares each with the walk.
      old_cost = fn_facts(f)[1][:cost]
      pieces = st[:hoist] + eh_in
      now = before + st[:grown]
      pieces.each { |h| now += node_count(h) }
      eh_out.each { |h| now -= node_count(h) }
      fn_facts(forms[i])[1][:count] = now
      if old_cost
        cost = old_cost + st[:cost_grown]
        pieces.each { |h| cost += node_cost(h) }
        eh_out.each { |h| cost -= node_cost(h) }
        fn_facts(forms[i])[1][:cost] = cost
      end
      e = ref_cache[i]
      if e && e[0].equal?(f)
        delta = st[:refs]
        count_ref_atoms(pieces, delta)
        gone = Hash.new(0)
        count_ref_atoms(eh_out, gone)
        gone.each { |k, v| delta[k] -= v }
        own = e[1].dup
        delta.each do |k, v|
          n = own[k] + v
          if n == 0 then own.delete(k)
          else own[k] = n
          end
        end
        ref_cache[i] = [forms[i], own]
      end
      if $inline_check
        raise BadIR, "inline_pass: node_count of #{name}: #{now}, a walk gives #{node_count(forms[i])}" unless now == node_count(forms[i])
        raise BadIR, "inline_pass: cost of #{name}" if old_cost && fn_facts(forms[i])[1][:cost] != node_cost(forms[i])
        if e && e[0].equal?(f)
          walked = Hash.new(0)
          count_ref_atoms(forms[i], walked)
          raise BadIR, "inline_pass: references of #{name}" unless walked == ref_cache[i][1]
        end
      end
      total += fn_count(forms[i]) - before - (st[:once_nodes] || 0)
      unit_total[unit] += fn_count(forms[i]) - before - (st[:once_nodes] || 0) if unit_total
      fns[name] = forms[i]
      # the new form's largest id is the last one the copies took (its next visit would otherwise walk it for that)
      ids[forms[i]] = st[:next] - 1
      reasons.delete(name)
      reasons.delete("#{name}\0local-arg")
      reasons.delete([name, :slot_arg])
      infos.delete(name)
      unless st[:attr_from].empty? || attrs.key?(name)
        src = attrs[st[:attr_from].first]
        attrs[name] = ["sycl-kernel-attr", f[1]] + src.drop(2)
        extra << attrs[name]
      end
    end
    inlined += round
    break if round == 0
  end
  end
  end
  $inline_local_only = false
  forms.concat(extra)
  forms = drop_dead_once(forms, ref_cache) if $device_module
  if report
    $stderr.write("pathb-ir-opt: inlined #{inlined} calls\n")
    refused.keys.each { |r| $stderr.write("pathb-ir-opt: refused #{refused[r]} call(s): #{r}\n") }
    if ENV["PATHB_IR_OPT_CALLEES"]
      reasons.each { |n, r| $stderr.write("pathb-ir-opt: callee #{n}: #{r}\n") if r }
    end
  end
  forms
end

def read_text(path)
  if path.nil? || path == "-"
    $stdin.read
  else
    File.open(path, "rb") { |f| f.read }
  end
end

# ---- scalar replacement of aggregates (--sroa) ----------------------------------------------------------------------------
# A struct slot whose object is only read and written at constant offsets is replaced by one scalar slot per field the object
# is accessed at. The accesses may go through the slot's address or through addresses derived from it (offset, bitcast).
# Slots that a copy connects form one group, which shares its fields. A group is refused when one of its addresses is used in a
# way the pass does not model (a call argument, a stored address, index, nonnull, a volatile access), when two fields overlap
# with other types, when a copy out of the group needs bytes that no field covers, or when a copy's size is not the object's.
# A copy into the group is a per-field copy; the bytes that no field reads are never written.

SROA_SIZES = { "bool" => 1, "char" => 1, "signed_char" => 1, "unsigned_char" => 1, "short" => 2, "unsigned_short" => 2,
               "int" => 4, "unsigned_int" => 4, "float" => 4, "long" => 8, "unsigned_long" => 8, "long_long" => 8,
               "unsigned_long_long" => 8, "double" => 8 }.freeze
SROA_CONTAINERS = %w[then else body step block].freeze
SROA_WORD_INTS = %w[char signed_char unsigned_char short unsigned_short int unsigned_int long unsigned_long long_long
                    unsigned_long_long].freeze

def scalar_size_of(t)
  if t.is_a?(String)
    SROA_SIZES[t]
  elsif head(t) == "ptr"
    8
  elsif head(t) == "const" && t.length == 2
    scalar_size_of(t[1])
  end
end

def all_forms(x, out = [])
  if x.is_a?(Array)
    out << x
    x.each { |y| all_forms(y, out) }
  end
  out
end

def atoms_flat(x, out = [])
  if x.is_a?(Array)
    x.each { |y| atoms_flat(y, out) }
  else
    out << x
  end
  out
end

class SroaGroups
  def initialize
    @parent = {}
  end

  def find(x)
    @parent[x] = x unless @parent.key?(x)
    root = x
    root = @parent[root] while @parent[root] != root
    @parent[x] = root
    root
  end

  def union(a, b)
    ra = find(a)
    rb = find(b)
    @parent[ra] = rb unless ra == rb
  end
end

# Returns the children of a function with the candidate slots replaced (or the same children when nothing changes).
# A pointer slot that holds the address of a struct slot (the inlined callee's copy of its `this`) is read as that address. Its one
# store is removed when every other use is a let of a load of the slot, after the store in the same statement list (straight-line
# code, so the store dominates the loads), and when the stored value is the struct slot's address, or an offset or bitcast of it
# that is defined earlier in that list. Each such load becomes the address (offset of the struct slot). Anything else stays.
def promote_address_slots(children)
  ptr_slots = {}
  struct_slots = {}
  children.each do |f|
    next unless head(f) == "slot"
    t = f[2]
    t = t[1] while head(t) == "const"
    ptr_slots[unq(f[1])] = true if head(t) == "ptr"
    # a scalar slot too: a reference to a local (`const int64_t &i00 = i0;`) is its address in a pointer slot, and
    # forwarding it leaves the local's address to sroa_function, which takes an address-taken scalar as a one-field object
    struct_slots[unq(f[1])] = true if %w[struct array].include?(head(unqualified(f[2]))) || scalar_size_of(f[2])
  end
  return children if ptr_slots.empty?
  counts = Hash.new(0)
  slot_atom_counts(children, counts)
  promoted_count = [0]
  ptr_atom = {}
  ptr_slots.each_key { |n| ptr_atom["$\"#{n}\""] = true }
  has_store = IdentityMap.new   # filled below, before the walk
  promote_in_list = lambda do |list|
    i = 0
    orig = 0    # i in the list as it was when idx was built (each promotion deletes the statement at i)
    idx = nil   # built on the first store to a pointer slot (suffix_index)
    addr = {}   # value name => [struct slot name, byte offset], defined in this list so far
    while i < list.length
      f = list[i]
      if head(f) == "store" && f.length == 4 && f[2].is_a?(String) && f[2].start_with?("$\"") && ptr_slots[unq(f[2])]
        n = unq(f[2])
        v = f[3]
        target = nil
        if v.is_a?(String) && v.start_with?("$\"") && struct_slots[unq(v)]
          target = [unq(v), 0]
        elsif v.is_a?(String) && addr[v]
          target = addr[v]
        end
        if target
          # the uses of the slot's atom in the statements after the store, from one index of the list (the walk of the
          # statements after each store made the pass quadratic in a long list). The index stays exact: a promotion changes
          # only the uses of its own slot, which has no store left in the list after it.
          idx ||= suffix_index(list, i, ptr_atom)
          atom = "$\"#{n}\""
          rest_count = 0
          (idx[:count][atom] || []).each { |j, c| rest_count += c if j > orig }
        end
        if target && counts[atom] == 1 + rest_count
          later = lambda { |key| (idx[key][atom] || []).select { |j, _| j > orig }.map { |_, sf| sf } }
          loads = later.call(:load).select { |sf| head(sf) == "load" && sf.length == 3 && sf[2] == atom }
          lets = later.call(:let).select { |sf| head(sf) == "let" && sf.length == 4 && head(sf[3]) == "load" && sf[3][2] == atom }
          # another store to the slot after this one: a load after it may read another address (promote_same_address_slots)
          restores = later.call(:store).count { |sf| head(sf) == "store" && sf[2] == atom }
          if lets.length == loads.length && lets.length > 0 && restores == 0
            lets.each { |sf| sf[3] = ["offset", "$\"#{target[0]}\"", target[1].to_s] }
            list.delete_at(i)
            orig += 1
            promoted_count[0] += 1
            next
          end
        end
      elsif head(f) == "let" && f.length == 4 && f[1].is_a?(String) && f[1].start_with?("%")
        rv = f[3]
        if head(rv) == "offset" && rv.length == 3 && rv[1].is_a?(String) && rv[1].start_with?("$\"") && struct_slots[unq(rv[1])]
          addr[f[1]] = [unq(rv[1]), rv[2].to_i]
        elsif head(rv) == "bitcast" && rv.length == 3 && rv[2].is_a?(String) && rv[2].start_with?("$\"") && struct_slots[unq(rv[2])]
          addr[f[1]] = [unq(rv[2]), 0]
        elsif head(rv) == "offset" && rv.length == 3 && rv[1].is_a?(String) && addr[rv[1]]
          addr[f[1]] = [addr[rv[1]][0], addr[rv[1]][1] + rv[2].to_i]
        elsif head(rv) == "bitcast" && rv.length == 3 && rv[2].is_a?(String) && addr[rv[2]]
          addr[f[1]] = addr[rv[2]].dup
        elsif $sroa_split && rv.is_a?(String) && addr[rv]   # a copy of an address
          addr[f[1]] = addr[rv].dup
        end
      end
      i += 1
      orig += 1
    end
    list.each { |x| promote_in_list.call(x) if x.is_a?(Array) && has_store[x] }
  end
  # the forms with a store to a pointer slot inside: the walk skips the others, where it finds nothing to do (a form keeps its
  # entry when its store goes, which only costs the walk)
  mark = lambda do |x|
    found = head(x) == "store" && x.length == 4 && x[2].is_a?(String) && ptr_atom[x[2]]
    x.each { |y| found = true if y.is_a?(Array) && mark.call(y) }
    has_store[x] = true if found
    found
  end
  mark.call(children)
  # a store of a value that is itself a promoted load becomes visible to the next round
  4.times do
    before = promoted_count[0]
    promote_in_list.call(children)
    break if promoted_count[0] == before
  end
  children
end

# The scalar slots of a function (by name) whose atom is used other than as the address of a load or store: their address
# is taken (a reference, a pointer to a local).
def address_taken_scalar_slots(children)
  scalars = {}
  children.each { |f| scalars["$\"#{unq(f[1])}\""] = unq(f[1]) if head(f) == "slot" && scalar_size_of(f[2]) }
  return {} if scalars.empty?
  counts = Hash.new(0)
  slot_atom_counts(children, counts)
  direct = Hash.new(0)
  all_forms(children).each do |s|
    direct[s[2]] += 1 if (head(s) == "load" || head(s) == "store") && s.length >= 3 && s[2].is_a?(String) && scalars[s[2]]
  end
  taken = {}
  scalars.each { |atom, n| taken[n] = true if counts[atom] > direct[atom] }
  taken
end

# counts[a] += 1 for each slot atom $"..." in x (atoms_flat without the array).
def slot_atom_counts(x, counts)
  x.each do |y|
    if y.is_a?(Array)
      slot_atom_counts(y, counts)
    elsif y.is_a?(String) && y.start_with?("$\"")
      counts[y] += 1
    end
  end
  counts
end

# The same for a pointer slot with several stores (an unrolled loop that calls a member function stores `this` in each
# iteration): when every store writes one address (the same struct slot and byte offset) and every other use is a let of a
# load, each load is that address and the stores go. A load before every store reads an uninitialized pointer, so it may be
# given the address too.
def promote_same_address_slots(children)
  ptr_slots = {}
  struct_slots = {}
  children.each do |f|
    next unless head(f) == "slot"
    t = f[2]
    t = t[1] while head(t) == "const"
    ptr_slots[unq(f[1])] = true if head(t) == "ptr"
    # a scalar slot too, as in promote_address_slots: the temporary of a `const int &` argument in each copy of an
    # unrolled loop (llama.cpp's get_int_b4(x, k0 + 0)) is one slot whose address each copy stores in the same pointer slot
    struct_slots[unq(f[1])] = true if %w[struct array].include?(head(unqualified(f[2]))) || scalar_size_of(f[2])
  end
  return children if ptr_slots.empty?
  counts = Hash.new(0)
  slot_atom_counts(children, counts)
  targets = {}   # pointer slot => [target, ...] (nil for a store it cannot resolve)
  lets = Hash.new { |h, k| h[k] = [] }
  walk = lambda do |list, outer|
    addr = outer.dup   # value name => [struct slot name, byte offset]; the registers of enclosing lists are visible
    list.each do |f|
      next unless f.is_a?(Array)
      if head(f) == "store" && f.length == 4 && f[2].is_a?(String) && f[2].start_with?("$\"") && ptr_slots[unq(f[2])]
        v = f[3]
        t = if v.is_a?(String) && v.start_with?("$\"") && struct_slots[unq(v)] then [unq(v), 0]
            elsif v.is_a?(String) then addr[v]
            end
        (targets[unq(f[2])] ||= []) << t
      elsif head(f) == "let" && f.length == 4
        rv = f[3]
        if head(rv) == "load" && rv.length == 3 && rv[2].is_a?(String) && rv[2].start_with?("$\"") && ptr_slots[unq(rv[2])]
          lets[unq(rv[2])] << f
        elsif head(rv) == "offset" && rv.length == 3 && rv[1].is_a?(String) && rv[1].start_with?("$\"") && struct_slots[unq(rv[1])]
          addr[f[1]] = [unq(rv[1]), rv[2].to_i]
        elsif head(rv) == "bitcast" && rv.length == 3 && rv[2].is_a?(String) && rv[2].start_with?("$\"") && struct_slots[unq(rv[2])]
          addr[f[1]] = [unq(rv[2]), 0]
        elsif head(rv) == "offset" && rv.length == 3 && addr[rv[1]]
          addr[f[1]] = [addr[rv[1]][0], addr[rv[1]][1] + rv[2].to_i]
        elsif head(rv) == "bitcast" && rv.length == 3 && addr[rv[2]]
          addr[f[1]] = addr[rv[2]].dup
        end
      elsif head(f) == "set" && f[1].is_a?(String)
        addr.delete(f[1])
      end
      walk.call(f, addr) unless head(f) == "let" || head(f) == "store"
    end
  end
  walk.call(children, {})
  done = {}
  targets.each do |n, ts|
    next if ts.include?(nil) || ts.uniq.length != 1 || lets[n].empty?
    next unless counts["$\"#{n}\""] == ts.length + lets[n].length
    t = ts[0]
    lets[n].each { |f| f[3] = ["offset", "$\"#{t[0]}\"", t[1].to_s] }
    done["$\"#{n}\""] = true
  end
  return children if done.empty?
  drop = lambda do |list|
    list.reject { |f| head(f) == "store" && f.length == 4 && done[f[2]] }.map { |f| f.is_a?(Array) ? drop.call(f) : f }
  end
  drop.call(children)
end

# memcpy, or the static memcpy that cuda-rewrite defines in a device unit (a loop of bytes): its name is directly in the unit's
# _INTERNAL_ namespace, _ZN<n>_INTERNAL_<unit>6memcpyEPvPKvm.
def memcpy_name?(sym)
  return true if sym == "&\"memcpy\""
  return false unless $device_module && sym.is_a?(String) && sym.end_with?("6memcpyEPvPKvm\"") && sym.start_with?("&\"_ZN")
  k = 5
  n = 0
  while k < sym.length && sym.getbyte(k) >= 48 && sym.getbyte(k) <= 57
    n = n * 10 + sym.getbyte(k) - 48
    k += 1
  end
  sym[k, 10] == "_INTERNAL_" && sym[(k + n)..-1] == "6memcpyEPvPKvm\""
end

$struct_aligns = {}   # --device-module: struct name => its alignment, from the slots and the by-value parameters of the module

def collect_struct_aligns(x)
  if (head(x) == "slot" || head(x) == "byval") && x.length >= 4
    t = unqualified(x[head(x) == "slot" ? 2 : 1])
    $struct_aligns[t[1]] = x[-1].to_i if head(t) == "struct" && int_text?(x[-1])
  end
  x.each { |y| collect_struct_aligns(y) if y.is_a?(Array) }
end

# The registers that are a pointer converted to a pointer to void => the alignment of what the pointer points to; a slot that
# holds such a pointer, stored once (the argument's temporary), gives it to its loads.
def pointer_sources(list)
  type = {}
  out = {}
  slot = {}
  stores = Hash.new(0)
  forms = all_forms(list)
  forms.each do |x|
    slot["$#{x[1]}"] = x[4].to_i if head(x) == "slot" && x.length >= 5
    stores[x[2]] += 1 if head(x) == "store" && x[2].is_a?(String)
  end
  held = {}
  forms.each do |x|
    if head(x) == "store" && x.length == 4 && x[2].is_a?(String) && stores[x[2]] == 1 && x[3].is_a?(String) && out[x[3]]
      held[x[2]] = out[x[3]]
    end
    next unless (head(x) == "let" && x.length == 4) || head(x) == "param"
    type[x[1]] = unqualified(x[head(x) == "let" ? 2 : 3])
    next unless head(x) == "let" && x[3].is_a?(Array)
    out[x[1]] = held[x[3][2]] if head(x[3]) == "load" && held[x[3][2]]
    if head(x[3]) == "offset" && (a = slot[x[3][1]])   # a part of a slot: as far as the slot's alignment and the offset give it
      a /= 2 while a > 1 && x[3][2].to_i % a != 0
      slot[x[1]] = a
    end
    next unless head(x[3]) == "bitcast"
    if slot[x[3][2]]
      out[x[1]] = slot[x[3][2]]
      next
    end
    t = type[x[3][2]]
    next unless head(t) == "ptr"
    t = unqualified(t[1])
    t = unqualified(t[2]) while head(t) == "array"
    a = head(t) == "struct" ? $struct_aligns[t[1]] : scalar_size_of(t)
    out[x[1]] = [a.to_i, 1].max
  end
  out
end

# A call of memcpy with a constant size is a copy of that many bytes (alignment 1), which the scalar replacement models (the
# call would make both objects escape); its result is the destination.
# --device-module: the alignment is that of the types the two pointers were converted to void * from, as clang takes it.
def memcpy_to_copy(list, types = nil)
  types ||= $device_module ? pointer_sources(list) : {}
  out = []
  list.each do |s|
    call = head(s) == "let" ? s[3] : (head(s) == "eval" ? s[1] : nil)
    if head(call) == "call" && call.length == 6 && memcpy_name?(call[2]) && head(call[5]) == "const" && int_text?(call[5][2]) &&
       call[3].is_a?(String) && call[4].is_a?(String)
      align = [types[call[3]] || 1, types[call[4]] || 1].min
      out << ["copy", call[5][2], call[3], call[4], align.to_s]
      out << ["let", s[1], s[2], call[3]] if head(s) == "let"
      next
    end
    out << (s.is_a?(Array) ? memcpy_to_copy(s, types) : s)
  end
  out
end

def count_in_forms(list, atom)
  atoms_flat(list).count { |a| a == atom }
end

# The uses of the pointer slots' atoms in the statements list[from..], keyed by the statement's position: :count (atom =>
# [[position, count]]), and the forms that may be a load, a let of a load, or a store of each atom (:load, :let, :store =>
# atom => [[position, form]]), in the order of a walk of the statements (all_forms).
def suffix_index(list, from, ptr_atom)
  idx = { count: {}, load: {}, let: {}, store: {} }
  j = from
  walk = lambda do |x, cnt|
    if x.is_a?(Array)
      h = x[0]
      if h == "load" && x.length == 3 && ptr_atom[x[2]]
        (idx[:load][x[2]] ||= []) << [j, x]
      elsif h == "let" && x.length == 4 && head(x[3]) == "load" && ptr_atom[x[3][2]]
        (idx[:let][x[3][2]] ||= []) << [j, x]
      elsif h == "store" && x.length >= 3 && ptr_atom[x[2]]
        (idx[:store][x[2]] ||= []) << [j, x]
      end
      x.each { |y| walk.call(y, cnt) }
    elsif ptr_atom[x]
      cnt[x] += 1
    end
  end
  while j < list.length
    cnt = Hash.new(0)
    walk.call(list[j], cnt)
    cnt.each { |a, c| (idx[:count][a] ||= []) << [j, c] }
    j += 1
  end
  idx
end

# [all_forms(list[from..]), count_in_forms(list[from..], atom)] in one walk (the same forms, in the same order).
def suffix_forms_and_count(list, from, atom)
  forms = []
  count = 0
  walk = lambda do |x|
    if x.is_a?(Array)
      forms << x
      x.each { |y| walk.call(y) }
    elsif x == atom
      count += 1
    end
  end
  rest = list[from..]
  forms << rest   # all_forms of the array includes the array itself
  rest.each { |y| walk.call(y) }
  [forms, count]
end

# --device-module: an object accessed as two types at one offset, or by accesses that overlap in part (a half2 read as its 32
# bits, a union of a uint2 and an unsigned long), is split into unsigned integers at every access's edges, and an access of
# another type or of several pieces is put together from them (split_load, split_store). In a GPU's thread memory it would cost
# a memory access each time.
SPLIT_INT = { 1 => "unsigned_char", 2 => "unsigned_short", 4 => "unsigned_int", 8 => "unsigned_long" }.freeze

# The fields of a group: { offset => type }, from its accesses { offset => { type => true } }; nil when it cannot be split.
def split_fields(acc)
  list = []
  acc.each { |k, ts| ts.each_key { |t| list << [k, scalar_size_of(t).to_i, t] } }
  return nil if list.any? { |a| a[1] == 0 }
  list = list.sort_by { |a| [a[0], a[1]] }
  out = {}
  i = 0
  while i < list.length
    j = i + 1
    stop = list[i][0] + list[i][1]
    while j < list.length && list[j][0] < stop
      e = list[j][0] + list[j][1]
      stop = e if e > stop
      j += 1
    end
    part = list[i...j]
    i = j
    if part.length == 1
      out[part[0][0]] = part[0][2]
      next
    end
    same = part.all? { |a| a[0] == part[0][0] && a[1] == part[0][1] }
    if same && part.all? { |a| head(a[2]) == "ptr" }
      out[part[0][0]] = ["ptr", "void"]
      next
    end
    cuts = {}
    part.each { |a| cuts[a[0]] = cuts[a[0] + a[1]] = true }
    ks = cuts.keys.sort
    (0...(ks.length - 1)).each do |n|
      k = ks[n]
      while k < ks[n + 1]
        c = [8, 4, 2, 1].find { |z| k % z == 0 && k + z <= ks[n + 1] }
        out[k] = SPLIT_INT[c]
        k += c
      end
    end
  end
  out
end

# --device-module: the width of the pieces in which a field of type t at offset k of the memory side of a copy must be moved, when the
# copy's alignment does not allow the whole (the GPU faults on a misaligned access); nil when it does, or when no alignment is given.
def unaligned_piece(copy, k, t)
  return nil unless $device_module && copy.length >= 5
  size = scalar_size_of(t).to_i
  w = [copy[4].to_i, 1].max
  w /= 2 while w > 1 && k % w != 0
  size > w && SPLIT_INT.key?(size) && SPLIT_INT.key?(w) ? w : nil
end

# The pointers to those pieces, from p + k: offset in the field => register
def piece_pointers(p, k, t, w, fresh, out)
  at = {}
  0.step(scalar_size_of(t).to_i - 1, w) do |o|
    at[o] = fresh.call
    out << ["let", at[o], ["ptr", SPLIT_INT[w]], ["offset", p, (k + o).to_s]]
  end
  at
end

# The statements that leave the value of type t at offset k of the object, whose fields are fs, in the register v.
# slot_of: the field slot's name of an offset; tmp: makes a scalar slot of a type, for a value moved between an integer and
# a float or a pointer as bits.
def split_load(v, t, k, fs, slot_of, fresh, tmp)
  size = scalar_size_of(t).to_i
  return [["let", v, t, ["load", t, slot_of.call(k)]]] if fs[k] == t
  out = []
  if t == "bool"   # a byte of an integer field (the object was zeroed a word at a time)
    b = fresh.call
    out = split_load(b, "unsigned_char", k, fs, slot_of, fresh, tmp)
    return out << ["let", v, t, ["ne", "unsigned_char", b, ["const", "unsigned_char", "0"]]]
  end
  if head(t) == "ptr" && head(fs[k]) == "ptr"
    p = fresh.call
    return [["let", p, fs[k], ["load", fs[k], slot_of.call(k)]], ["let", v, t, ["bitcast", t, p]]]
  end
  u = SPLIT_INT[size]
  wide = size == 8 ? "unsigned_long" : "unsigned_int"
  acc = nil
  pieces = fs.keys.select { |q| q >= k && q < k + size }.sort
  pieces.each do |q|
    x = fresh.call
    out << ["let", x, fs[q], ["load", fs[q], slot_of.call(q)]]
    un = SPLIT_INT[scalar_size_of(fs[q]).to_i]
    if fs[q] != un   # a signed field: its own bits, not the sign's copies
      y = fresh.call
      out << ["let", y, un, ["iconv", un, x]]
      x = y
    end
    if un != wide
      y = fresh.call
      out << ["let", y, wide, ["iconv", wide, x]]
      x = y
    end
    if q > k
      y = fresh.call
      out << ["let", y, wide, ["cshl", wide, x, ["const", "int", ((q - k) * 8).to_s]]]
      x = y
    end
    if acc
      y = fresh.call
      out << ["let", y, wide, ["or", wide, acc, x]]
      x = y
    end
    acc = x
  end
  if UNROLL_INT.key?(t) || SROA_WORD_INTS.include?(t)
    out << ["let", v, t, t == wide ? acc : ["iconv", t, acc]]
  else
    s = tmp.call(t)
    out << ["store", u, s, acc] << ["let", v, t, ["load", t, s]]
  end
  out
end

# The statements that store the value v of type t at offset k of the object.
def split_store(v, t, k, fs, slot_of, fresh, tmp)
  size = scalar_size_of(t).to_i
  return [["store", t, slot_of.call(k), v]] if fs[k] == t
  if head(t) == "ptr" && head(fs[k]) == "ptr"
    p = fresh.call
    return [["let", p, fs[k], ["bitcast", fs[k], v]], ["store", fs[k], slot_of.call(k), p]]
  end
  if t == "bool"
    b = fresh.call
    return [["let", b, "unsigned_char", ["iconv", "unsigned_char", v]]] + split_store(b, "unsigned_char", k, fs, slot_of, fresh, tmp)
  end
  out = []
  u = SPLIT_INT[size]
  wide = size == 8 ? "unsigned_long" : "unsigned_int"
  if UNROLL_INT.key?(t) || SROA_WORD_INTS.include?(t)
    bits = v
    if t != wide
      bits = fresh.call
      if size < 4 && t != u   # a signed narrow value: its own bits, not the sign's copies
        b = fresh.call
        out << ["let", b, u, ["iconv", u, v]]
        v = b
      end
      out << ["let", bits, wide, ["iconv", wide, v]]
    end
  else
    s = tmp.call(t)
    bits = fresh.call
    out << ["store", t, s, v] << ["let", bits, u, ["load", u, s]]
  end
  fs.keys.select { |q| q >= k && q < k + size }.sort.each do |q|
    x = bits
    if q > k
      x = fresh.call
      out << ["let", x, wide, ["cshr", wide, bits, ["const", "int", ((q - k) * 8).to_s]]]
    end
    if fs[q] != wide
      y = fresh.call
      out << ["let", y, fs[q], ["iconv", fs[q], x]]
      x = y
    end
    out << ["store", fs[q], slot_of.call(q), x]
  end
  out
end

def sroa_function(children, counter)
  children = memcpy_to_copy(children)
  children = promote_address_slots(children)
  children = promote_same_address_slots(children)
  slots = {}   # name => [type, size, align]
  taken = address_taken_scalar_slots(children)
  children.each do |f|
    # an array or a const struct too: the fields are the offsets and types the object is accessed at. A scalar slot
    # whose address is used (a reference to it, forwarded by promote_address_slots) is an object of one field: when
    # every use of the address is a modelled one, its accesses become accesses of the field slot, which the back ends
    # keep in a register.
    next unless head(f) == "slot" && !contains_wgs?(f[2])
    next unless %w[struct array].include?(head(unqualified(f[2]))) || taken[unq(f[1])] || ($sroa_split && head(unqualified(f[2])) == "union")
    slots[unq(f[1])] = [f[2], f[3].to_i, f[4].to_i]
  end
  return children if slots.empty?

  # the names an address can have: "$\"name\"" for a slot, "%N" for a value derived from one
  alias_of = {}   # value name => [slot name, byte offset]
  base_of = lambda do |a|
    next nil unless a.is_a?(String)
    if a.start_with?("$\"") && slots.key?(unq(a))
      [unq(a), 0]
    else
      alias_of[a]
    end
  end
  all = all_forms(children)
  all.each do |s|
    next unless head(s) == "let" && s.length == 4 && s[1].is_a?(String) && s[1].start_with?("%")
    rv = s[3]
    if head(rv) == "offset" && rv.length == 3 && base_of.call(rv[1])
      b = base_of.call(rv[1])
      alias_of[s[1]] = [b[0], b[1] + rv[2].to_i]
    elsif head(rv) == "bitcast" && rv.length == 3 && base_of.call(rv[2])
      alias_of[s[1]] = base_of.call(rv[2]).dup
    elsif rv.is_a?(String) && base_of.call(rv)
      alias_of[s[1]] = base_of.call(rv).dup   # a copy of an address
    end
  end

  # the uses each name may have: the positions the pass models
  allowed = Hash.new(0)
  all.each do |s|
    case head(s)
    when "load", "store"
      allowed[s[2]] += 1 if s[2].is_a?(String)
    when "copy"
      allowed[s[2]] += 1 if s[2].is_a?(String)
      allowed[s[3]] += 1 if s[3].is_a?(String)
    when "nonnull"
      # the address of an object is never null: the check goes with the object
      allowed[s[1]] += 1 if s.length == 2 && s[1].is_a?(String)
    when "let"
      next unless s.length == 4 && alias_of.key?(s[1])
      allowed[s[1]] += 1
      rv = s[3]
      if head(rv) == "offset" then allowed[rv[1]] += 1
      elsif head(rv) == "bitcast" then allowed[rv[2]] += 1
      elsif rv.is_a?(String) then allowed[rv] += 1
      end
    end
  end
  total = Hash.new(0)
  atoms_flat(children).each { |a| total[a] += 1 if a.is_a?(String) && (a.start_with?("$\"") || alias_of.key?(a)) }

  groups = SroaGroups.new
  slots.each_key { |n| groups.find(n) }
  refused = {}
  refuse_names = []   # slots refused before the groups are merged: the refusal goes to their group after the merges
  fields = Hash.new { |h, k| h[k] = {} }   # slot name => { offset => type }
  accesses = {}   # $sroa_split: slot name => { offset => { type => true } }
  copies = []
  total.each do |a, cnt|
    b = base_of.call(a)
    next unless b
    next if cnt == allowed[a]
    $stderr.write("sroa: #{$sroa_fn} #{b[0]}: #{a} used #{cnt} times, #{allowed[a]} in modelled positions\n") if $sroa_debug
    all.each { |sf| $stderr.write("sroa:   use in #{head(sf)} #{sf.map { |x| x.is_a?(Array) ? head(x).to_s : x.to_s }.join(' ')[0, 120]}\n") if $sroa_debug && sf.include?(a) } if $sroa_debug
    refuse_names << b[0]
  end
  all.each do |s|
    case head(s)
    when "load", "store"
      next unless s.length >= 3
      b = base_of.call(s[2])
      next unless b
      ty = s[1]
      if $sroa_split
        ((accesses[b[0]] ||= {})[b[1]] ||= {})[unqualified(ty)] = true
      elsif fields[b[0]].key?(b[1]) && fields[b[0]][b[1]] != ty
        $stderr.write("sroa: #{$sroa_fn} #{b[0]}: field #{b[1]} with two types\n") if $sroa_debug
        refuse_names << b[0]
      else
        fields[b[0]][b[1]] = ty
      end
      vb = base_of.call(s[3]) if head(s) == "store"
      refuse_names << vb[0] if vb
    when "copy"
      db = base_of.call(s[2])
      sb = base_of.call(s[3])
      next unless db || sb
      # the copy's ALIGN (its last item) is the object's alignment: a filler field may not be wider than it
      copies << [db, sb, s[1].to_i, s.length >= 5 ? s[4].to_i : 1]
    end
  end
  # a copy of part of one slot into part of another (a member of struct type: `h2.x` of a half2 into a half) is a partial
  # copy: the two slots are not one group, their fields in the copied range are made the same (project_partials) and the
  # copy becomes field moves
  partials = []
  copies.each do |db, sb, bytes|
    if db && sb && !(db[1] == 0 && sb[1] == 0 && bytes == slots[db[0]][1] && bytes == slots[sb[0]][1])
      partials << [db, sb, bytes]
      next
    end
    groups.union(db[0], sb[0]) if db && sb
    [db, sb].each do |b|
      next unless b
      refused[groups.find(b[0])] = true if b[1] != 0 || bytes != slots[b[0]][1]
    end
  end
  copies.reject! { |db, sb, bytes| partials.any? { |p| p[0].equal?(db) && p[1].equal?(sb) && p[2] == bytes } }
  refuse_names.each { |n| refused[groups.find(n)] = true }
  # --device-module: an object filled by a 16-byte copy from memory of alignment 16 (ggml_cuda_memcpy_1<16> of a K row into
  # flash attention's half2 tmp[4]) stays whole: pathb-ptx-emit keeps it in registers and moves it with one ld.v4, where
  # its fields would each be a load of their own
  if $device_module
    copies.each do |db, sb, bytes, align|
      refused[groups.find(db[0])] = true if db && !sb && bytes == 16 && align >= 16 && slots[db[0]][1] == 16
    end
  end
  group_fields = Hash.new { |h, k| h[k] = {} }
  slots.each_key do |n|
    g = groups.find(n)
    fields[n].each do |k, t|
      # two slots of a group (joined by a whole copy) accessed at one offset with two types: the object has no one
      # layout (a struct of an unsigned short copied to a char2 and read a byte at a time), so it stays in memory
      if group_fields[g].key?(k) && group_fields[g][k] != t
        $stderr.write("sroa: #{$sroa_fn} #{n}: field #{k} with two types in its group\n") if $sroa_debug
        refused[g] = true
      end
      group_fields[g][k] = t
    end
  end
  # the fields of each side of a partial copy, inside the copied range, are given to the other side (shifted), until
  # nothing changes; a field that crosses the range's edge, or two types at one offset, refuses both groups
  project_partials = lambda do
    loop do
      changed = false
      partials.each do |db, sb, bytes|
        gd = groups.find(db[0])
        gs = groups.find(sb[0])
        [[gs, sb[1], gd, db[1]], [gd, db[1], gs, sb[1]]].each do |ga, oa, gb, ob|
          group_fields[ga].to_a.each do |k, t|
            sz = scalar_size_of(t).to_i
            next if k + sz <= oa || k >= oa + bytes
            if k < oa || k + sz > oa + bytes || sz == 0
              refused[ga] = refused[gb] = true
              next
            end
            k2 = k - oa + ob
            if !group_fields[gb].key?(k2)
              group_fields[gb][k2] = t
              changed = true
            elsif group_fields[gb][k2] != t
              refused[ga] = refused[gb] = true
            end
          end
        end
      end
      break unless changed
    end
  end
  if $sroa_split
    # each group's accesses, and those that partial copies bring from the other side, cut at the copy's edges, until the
    # fields of both sides agree
    acc = Hash.new { |h, k| h[k] = {} }
    accesses.each { |n, ks| ks.each { |k, ts| ts.each_key { |t| (acc[groups.find(n)][k] ||= {})[t] = true } } }
    rounds = 0
    loop do
      changed = false
      acc.keys.each do |g|
        fs = split_fields(acc[g])
        refused[g] = true if fs.nil?
        group_fields[g] = fs || {}
      end
      partials.each do |db, sb, bytes|
        gd = groups.find(db[0])
        gs = groups.find(sb[0])
        [[gs, sb[1], gd, db[1]], [gd, db[1], gs, sb[1]]].each do |ga, oa, gb, ob|
          group_fields[ga].to_a.each do |k, t|
            e = k + scalar_size_of(t).to_i
            next if e <= oa || k >= oa + bytes
            if k < oa || e > oa + bytes   # cut at the edge: the widest aligned pieces on both sides of it
              q = k
              while q < e
                edge = [oa, oa + bytes, e].find { |x| x > q }
                w = [4, 2, 1].find { |c| q % c == 0 && q + c <= edge }
                (acc[ga][q] ||= {})[SPLIT_INT[w]] = true
                q += w
              end
              changed = true
              next
            end
            ts = (acc[gb][k - oa + ob] ||= {})
            next if ts[t]
            ts[t] = true
            changed = true
          end
        end
      end
      break unless changed
      rounds += 1
      if rounds > 20
        partials.each { |db, sb, _| refused[groups.find(db[0])] = refused[groups.find(sb[0])] = true }
        break
      end
    end
  else
    project_partials.call
  end
  group_fields.each do |g, fs|
    fs.each { |k, t| refused[g] = true if scalar_size_of(t).nil? }
    keys = fs.keys.sort
    keys.each_cons(2) do |a, b|
      if a + scalar_size_of(fs[a]).to_i > b
        $stderr.write("sroa: fields overlap at #{a} and #{b}\n") if $sroa_debug
        refused[g] = true
      end
    end
  end
  # a copy out of the group must write every byte of the object: the bytes no access reads get filler fields. The group's
  # copy in (from memory) gives them their values, so they are defined; a group that is only written is refused above when
  # its fields overlap.
  copies.each do |db, sb, bytes, align|
    next if db || !sb
    g = groups.find(sb[0])
    fs = group_fields[g]
    pos = 0
    fs.keys.sort.each do |k|
      refused[g] = true if k < pos
      pos = k + scalar_size_of(fs[k]).to_i
    end
    if pos > bytes
      refused[g] = true
    else
      gap_start = 0
      occupied = fs.keys.sort
      cursor = 0
      limit = bytes
      while cursor < limit
        if fs.key?(cursor)
          cursor += scalar_size_of(fs[cursor]).to_i
          next
        end
        nxt = occupied.find { |k| k > cursor } || limit
        nxt = limit if nxt > limit
        while cursor < nxt
          chunk = [8, 4, 2, 1].find { |c| c <= align && cursor % c == 0 && cursor + c <= nxt }
          fs[cursor] = { 8 => "unsigned_long", 4 => "unsigned_int", 2 => "unsigned_short", 1 => "unsigned_char" }[chunk]
          cursor += chunk
        end
      end
    end
  end
  unless partials.empty?
    # the fillers of a copy out may have given a group new fields in a copied range: project them and check again
    project_partials.call
    group_fields.each do |g, fs|
      keys = fs.keys.sort
      keys.each_cons(2) { |a, b| refused[g] = true if a + scalar_size_of(fs[a]).to_i > b }
    end
    # a partial copy is field moves only when both sides are replaced
    loop do
      changed = false
      partials.each do |db, sb, _|
        gd = groups.find(db[0])
        gs = groups.find(sb[0])
        next if refused[gd] == refused[gs]
        refused[gd] = refused[gs] = true
        changed = true
      end
      break unless changed
    end
  end
  replaced = {}
  slots.each_key { |n| replaced[n] = true unless refused[groups.find(n)] }
  return children if replaced.empty?

  field_name = lambda { |n, k| "\"#{n}.f#{k}\"" }
  fresh = lambda do
    counter[:n] += 1
    "%#{counter[:n]}"
  end
  fs_of = lambda { |n| group_fields[groups.find(n)] }
  rewritable = lambda { |addr| (b = base_of.call(addr)) && replaced[b[0]] ? b : nil }

  tmp_slots = []
  tmp = lambda do |t|
    counter[:n] += 1
    n = "\"bits.#{counter[:n]}\""
    tmp_slots << ["slot", n, t, scalar_size_of(t).to_s, scalar_size_of(t).to_s]
    "$" + n
  end

  # the rewrite: an expression rewrites the accesses of the replaced slots; a statement list expands the copies
  rw_expr = nil
  rw_expr = lambda do |x|
    return x unless x.is_a?(Array)
    if head(x) == "load" && x.length == 3 && (b = rewritable.call(x[2]))
      ["load", x[1], "$" + field_name.call(b[0], b[1])]
    else
      x.map { |y| rw_expr.call(y) }
    end
  end
  rw_list = nil
  rw_stmt = nil
  expand_copy = nil
  rw_list = lambda do |list|
    res = []
    list.each do |s|
      unless s.is_a?(Array)
        res << s
        next
      end
      h = head(s)
      if h == "let" && s.length == 4 && alias_of.key?(s[1]) && replaced[alias_of[s[1]][0]]
        next
      elsif $sroa_split && h == "let" && s.length == 4 && head(s[3]) == "load" && s[3].length == 3 && (b = rewritable.call(s[3][2])) &&
            fs_of.call(b[0])[b[1]] != unqualified(s[3][1])
        res.concat(split_load(s[1], unqualified(s[3][1]), b[1], fs_of.call(b[0]), lambda { |k| "$" + field_name.call(b[0], k) }, fresh, tmp))
      elsif $sroa_split && h == "store" && s.length == 4 && (b = rewritable.call(s[2])) && fs_of.call(b[0])[b[1]] != unqualified(s[1])
        v = s[3]
        if v.is_a?(Array)
          v = fresh.call
          res << ["let", v, s[1], rw_expr.call(s[3])]
        end
        res.concat(split_store(v, unqualified(s[1]), b[1], fs_of.call(b[0]), lambda { |k| "$" + field_name.call(b[0], k) }, fresh, tmp))
      elsif h == "nonnull" && s.length == 2 && rewritable.call(s[1])
        next
      elsif h == "copy" && s.length >= 4 && (rewritable.call(s[2]) || rewritable.call(s[3]))
        res.concat(expand_copy.call(s))
      elsif SROA_CONTAINERS.include?(h) || h == "case" || h == "default"
        res << rw_stmt.call(s)
      else
        res << rw_stmt.call(s)
      end
    end
    res
  end
  rw_stmt = lambda do |s|
    h = head(s)
    if SROA_CONTAINERS.include?(h)
      [h] + rw_list.call(s.drop(1))
    elsif h == "store" && s.length == 4 && (b = rewritable.call(s[2]))
      ["store", s[1], "$" + field_name.call(b[0], b[1]), rw_expr.call(s[3])]
    elsif h == "if" || h == "loop" || h == "switch"
      s.map { |c| SROA_CONTAINERS.include?(head(c)) || head(c) == "case" || head(c) == "default" ? rw_list.call([c]).first : rw_expr.call(c) }
    else
      rw_expr.call(s)
    end
  end
  expand_copy = lambda do |s|
    bytes = s[1]
    db = rewritable.call(s[2])
    sb = rewritable.call(s[3])
    out = []
    if db && sb && partials.any? { |p| p[2] == bytes.to_i && base_of.call(s[2]) == p[0] && base_of.call(s[3]) == p[1] }
      # a partial copy: the source's fields in the range, every load before the stores (the ranges may overlap)
      moves = fs_of.call(sb[0]).select { |k, t| k >= sb[1] && k + scalar_size_of(t).to_i <= sb[1] + bytes.to_i }
      stores = []
      moves.sort.each do |k, t|
        v = fresh.call
        out << ["let", v, t, ["load", t, "$" + field_name.call(sb[0], k)]]
        stores << ["store", t, "$" + field_name.call(db[0], k - sb[1] + db[1]), v]
      end
      out.concat(stores)
    elsif db && sb
      fs_of.call(db[0]).each do |k, t|
        v = fresh.call
        out << ["let", v, t, ["load", t, "$" + field_name.call(sb[0], sb[1] + k)]]
        out << ["store", t, "$" + field_name.call(db[0], db[1] + k), v]
      end
    elsif db
      # --device-module: a copy in from memory whose alignment is 4 or more moves its integer fields a word at a time (a
      # 16-byte K row read into flash attention's half2 tmp[4] is two 8-byte loads, not eight 2-byte ones), each field
      # the word's bits at its offset (GPUs are little-endian)
      align = s.length >= 5 ? s[4].to_i : 1
      done = {}
      if $device_module && align >= 4
        fs = fs_of.call(db[0])
        w = [align, 8].min
        0.step(bytes.to_i - 1, w) do |base|   # Integer#step: mrbbc has no Range#step
          # the fields in the word, by offset (plain loops: mrbbc has no Hash#sum)
          lo = db[1] + base
          hi = lo + w
          inside = []
          fs.each { |k, t| inside << [k, t] if k >= lo && k < hi }
          next if inside.size < 2
          covered = 0
          ints = true
          inside.each do |kt|
            n = scalar_size_of(kt[1]).to_i
            covered += n
            ints = false unless SROA_WORD_INTS.include?(kt[1]) && kt[0] + n <= hi
          end
          next unless covered == w && ints
          wt = w == 8 ? "unsigned_long" : "unsigned_int"
          q = fresh.call
          word = fresh.call
          out << ["let", q, ["ptr", wt], ["offset", s[3], base.to_s]]
          out << ["let", word, wt, ["load", wt, q]]
          inside.sort_by { |kt| kt[0] }.each do |k, t|
            sh = (k - db[1] - base) * 8
            bits = word
            if sh > 0
              bits = fresh.call
              out << ["let", bits, wt, ["cshr", wt, word, ["const", "int", sh.to_s]]]
            end
            v = fresh.call
            out << ["let", v, t, ["iconv", t, bits]]
            out << ["store", t, "$" + field_name.call(db[0], k), v]
            done[k] = true
          end
        end
      end
      fs_of.call(db[0]).each do |k, t|
        next if done[k - db[1]] || done[k]
        if (w = unaligned_piece(s, k, t))   # memcpy(&word, bytes, 4)
          v = fresh.call
          at = piece_pointers(s[3], k, t, w, fresh, out)
          out.concat(split_load(v, t, 0, at.transform_values { SPLIT_INT[w] }, lambda { |o| at[o] }, fresh, tmp))
          out << ["store", t, "$" + field_name.call(db[0], db[1] + k), v]
          next
        end
        q = fresh.call
        v = fresh.call
        out << ["let", q, ["ptr", t], ["offset", s[3], k.to_s]]
        out << ["let", v, t, ["load", t, q]]
        out << ["store", t, "$" + field_name.call(db[0], db[1] + k), v]
      end
    else
      # a copy out to memory of alignment 4 or more stores its integer pieces a word at a time too
      align = s.length >= 5 ? s[4].to_i : 1
      done = {}
      if $sroa_split && align >= 4
        fs = fs_of.call(sb[0])
        w = [align, 8].min
        0.step(bytes.to_i - 1, w) do |base|
          lo = sb[1] + base
          inside = fs.keys.select { |k| k >= lo && k < lo + w }
          next if inside.size < 2
          covered = 0
          inside.each { |k| covered += SROA_WORD_INTS.include?(fs[k]) && k + scalar_size_of(fs[k]).to_i <= lo + w ? scalar_size_of(fs[k]).to_i : 100 }
          next unless covered == w
          v = fresh.call
          q = fresh.call
          out.concat(split_load(v, SPLIT_INT[w], lo, fs, lambda { |k| "$" + field_name.call(sb[0], k) }, fresh, tmp))
          out << ["let", q, ["ptr", SPLIT_INT[w]], ["offset", s[2], base.to_s]] << ["store", SPLIT_INT[w], q, v]
          inside.each { |k| done[k] = true }
        end
      end
      fs_of.call(sb[0]).each do |k, t|
        next if done[k]
        v = fresh.call
        if (w = unaligned_piece(s, k, t))
          out << ["let", v, t, ["load", t, "$" + field_name.call(sb[0], sb[1] + k)]]
          at = piece_pointers(s[2], k, t, w, fresh, out)
          out.concat(split_store(v, t, 0, at.transform_values { SPLIT_INT[w] }, lambda { |o| at[o] }, fresh, tmp))
          next
        end
        q = fresh.call
        out << ["let", v, t, ["load", t, "$" + field_name.call(sb[0], sb[1] + k)]]
        out << ["let", q, ["ptr", t], ["offset", s[2], k.to_s]]
        out << ["store", t, q, v]
      end
    end
    out
  end

  out = []
  children.each do |f|
    if head(f) == "slot" && replaced[unq(f[1])]
      fs_of.call(unq(f[1])).each { |k, t| out << ["slot", field_name.call(unq(f[1]), k), t, scalar_size_of(t), scalar_size_of(t)] }
    else
      out << f
    end
  end
  out = rw_list.call(out)
  first = out.index { |f| head(f) == "slot" } || 0
  tmp_slots.empty? ? out : out[0...first] + tmp_slots + out[first..-1]
end

# A value name %N (a digit after the %). A byte test: the regex it replaces was run on every atom.
def numbered_id?(a)
  return false unless a.is_a?(String) && a.length > 1 && a.getbyte(0) == 37
  d = a.getbyte(1)
  d >= 48 && d <= 57
end

# Every value a function uses is defined in it (a parameter, or a let or phi). A rewrite that loses a definition is refused.
def defined_values_ok?(children)
  defined = {}
  used = []
  walk = lambda do |x|
    if x.is_a?(Array)
      h = x[0]
      defined[x[1]] = true if (h == "let" || h == "phi" || h == "param" || h == "sret") && x[1].is_a?(String)
      x.each { |y| walk.call(y) }
    elsif numbered_id?(x)
      used << x
    end
  end
  walk.call(children)
  used.all? { |a| defined[a] }
end

# An index that a bounds check has proved to be 0 (`(bounds I 1)` traps unless 0 <= I < 1): (index B I S) is the address B. The
# check dominates the index in its statement list, or an enclosing one.
def fold_unit_index(list, unit, sets = IdentityMap.new)
  unit = unit.dup
  list.each_with_index do |s, i|
    next unless s.is_a?(Array)
    if head(s) == "bounds" && s.length == 3 && s[1].is_a?(String) && (s[2] == "1" || s[2] == "0x1")
      unit[s[1]] = true
    elsif head(s) == "let" && s.length == 4 && head(s[3]) == "index" && s[3].length == 4 && unit[s[3][2]]
      list[i] = ["let", s[1], s[2], ["offset", s[3][1], "0"]]
      next
    end
    # set is a store to a variable, not a new value: a register that s sets no longer holds the checked 0 after s, and inside s
    # the fact is dropped too, since a loop in s runs its body again with the set value
    set_registers(s, sets).each { |r| unit.delete(r) }
    s.each { |x| fold_unit_index(x, unit, sets) if x.is_a?(Array) }
  end
  list
end

# The registers that the sets in x (x itself included) assign, memoized per form in memo: the fold only replaces lets of an
# index, which hold no set, so a form's sets stay the same while it runs.
NO_SETS = [].freeze

def set_registers(x, memo)
  memo[x] ||= begin
    res = []
    res << x[1] if head(x) == "set" && x.length == 3 && x[1].is_a?(String)
    x.each { |y| res.concat(set_registers(y, memo)) if y.is_a?(Array) }
    res.empty? ? NO_SETS : res.uniq
  end
end

# ---- constant propagation through scalar slots (part of --sroa) -----------------------------------------------------------
# A scalar slot whose every use is a plain load or store of its type, and whose stores are constants, gives its loads the stored
# constant while the store is the latest one in the same statement list. Nested statements forget what they may store. A let that
# is a constant is replaced by the constant in its uses, and an index by a constant is an offset.
CPROP_SCALARS = ["bool", "char", "signed_char", "unsigned_char", "short", "unsigned_short", "int", "unsigned_int", "long",
                 "unsigned_long", "long_long", "unsigned_long_long", "float", "double"].freeze

def int_text?(t)
  return false unless t.is_a?(String) && t.length > 0
  k = t[0] == "-" ? 1 : 0
  return false if k >= t.length
  while k < t.length
    d = t.getbyte(k)
    return false if d < 48 || d > 57
    k += 1
  end
  true
end

def const_form?(x)
  head(x) == "const" && x.length == 3 && x[1].is_a?(String)
end

def cprop_function(children)
  scalar = {}
  children.each do |f|
    next unless head(f) == "slot"
    t = $sroa_split ? unqualified(f[2]) : f[2]   # a device function's `const int` parameter too, once it is inlined
    scalar[unq(f[1])] = t if t.is_a?(String) && CPROP_SCALARS.include?(t)
  end
  return children if scalar.empty?
  # one walk: the uses of each slot atom, its plain loads and stores of the slot's type, and the registers assigned with set
  uses = Hash.new(0)
  modelled = Hash.new(0)
  setted = {}
  scan = lambda do |x|
    h = x[0]
    if (h == "load" || h == "store") && x.length >= 3 && x[2].is_a?(String) && x[2].start_with?("$\"")
      modelled[x[2]] += 1 if scalar[unq(x[2])] == x[1]
    elsif h == "set" && x.length == 3
      # a register that is assigned with set is a variable, not a value: its let is never a constant (decided before the
      # walk, so no value is folded from it)
      setted[x[1]] = true
    end
    x.each do |y|
      if y.is_a?(Array)
        scan.call(y)
      elsif y.is_a?(String) && y.start_with?("$\"")
        uses[y] += 1
      end
    end
  end
  scan.call(children)
  eligible = {}
  scalar.each { |n, t| eligible[n] = true if uses["$\"#{n}\""] == modelled["$\"#{n}\""] && uses["$\"#{n}\""] > 0 }
  return children if eligible.empty?

  consts = {}   # value name => the constant form
  set_const = lambda { |name, val| consts[name] = val unless setted[name] }
  # the slots a statement may store (anywhere inside it)
  # Memoized per form: the walk only replaces the right side of a let (a load by a constant), which holds no store, so a
  # form's stores do not change while the walk runs. Nested containers are then read once, not once per enclosing container.
  stored_memo = IdentityMap.new
  stored_in = lambda do |x|
    next [] unless x.is_a?(Array)
    stored_memo[x] ||= begin
      res = []
      res << unq(x[2]) if head(x) == "store" && x.length >= 3 && x[2].is_a?(String) && x[2].start_with?("$\"")
      x.each { |y| res.concat(stored_in.call(y)) if y.is_a?(Array) }
      res.empty? ? NO_SETS : res.uniq
    end
  end
  resolve = lambda { |x| x.is_a?(String) && consts[x] ? consts[x] : x }
  walk = nil
  # at_case: what is known at each case of the switch around list, whatever ran before it in the text
  walk = lambda do |list, known0, at_case|
    known = known0.dup
    list.each do |s|
      next unless s.is_a?(Array)
      h = head(s)
      if h == "label"
        known = {}   # a goto comes from another place, where the slots may have other values
      elsif h == "case" || h == "default"
        known = at_case.dup
      elsif h == "store" && s.length == 4 && s[2].is_a?(String) && s[2].start_with?("$\"") && eligible[unq(s[2])]
        v = resolve.call(s[3])
        if const_form?(v)
          known[unq(s[2])] = v
        else
          known.delete(unq(s[2]))
        end
      elsif h == "let" && s.length == 4 && head(s[3]) == "load" && s[3].length == 3 && s[3][2].is_a?(String) && s[3][2].start_with?("$\"") && eligible[unq(s[3][2])] && known[unq(s[3][2])]
        c = known[unq(s[3][2])]
        s[3] = c
        set_const.call(s[1], c)
      elsif h == "let" && s.length == 4 && const_form?(s[3])
        set_const.call(s[1], s[3])
      elsif h == "let" && s.length == 4 && %w[wadd wsub wmul nadd nsub nmul].include?(head(s[3])) && s[3].length == 4 &&
            s[3][1] == "int" && const_form?(resolve.call(s[3][2])) && const_form?(resolve.call(s[3][3])) &&
            int_text?(resolve.call(s[3][2])[2]) && int_text?(resolve.call(s[3][3])[2])
        a = resolve.call(s[3][2])[2].to_i
        b = resolve.call(s[3][3])[2].to_i
        v = %w[wadd nadd].include?(head(s[3])) ? a + b : (%w[wsub nsub].include?(head(s[3])) ? a - b : a * b)
        # wadd/wsub/wmul wrap in the type's width (int is 32 bits, two's complement); nadd/nsub/nmul (pathb-dump --nsw) are
        # the same operations whose overflow the program does not have, so their wrapped value is as good
        v = ((v + 0x80000000) & 0xFFFFFFFF) - 0x80000000
        set_const.call(s[1], ["const", "int", v.to_s])
      elsif h == "if" || h == "loop" || h == "switch" || h == "block" || SROA_CONTAINERS.include?(h)
        # an if arm or a block runs once from here, so it keeps what is known; a loop or a switch can enter its body from
        # several points (each iteration, each case), so it keeps only what it does not store. What it stores is forgotten after it.
        inner_once = known.dup
        stored_in.call(s).each { |n| known.delete(n) }
        if SROA_CONTAINERS.include?(h)
          walk.call(s.drop(1), inner_once, at_case)
        elsif h == "if"
          s.drop(1).each { |c| walk.call(c.drop(1), inner_once, at_case) if c.is_a?(Array) && SROA_CONTAINERS.include?(head(c)) }
        else
          s.drop(1).each { |c| walk.call(c.drop(1), known.dup, h == "switch" ? known.dup : at_case) if c.is_a?(Array) && SROA_CONTAINERS.include?(head(c)) }
        end
      else
        # a statement with a store inside (none here, but keep the knowledge honest)
        stored_in.call(s).each { |n| known.delete(n) }
      end
    end
  end
  # the function's statements form the top list (its header forms are not statements)
  walk.call(children.reject { |f| head(f) == "slot" || head(f) == "params" || head(f) == "ret" }, {}, {})
  return children if consts.empty?
  subst = lambda do |x|
    if x.is_a?(Array)
      if head(x) == "let" && x.length == 4
        ["let", x[1], x[2], subst.call(x[3])]
      else
        x.map { |y| subst.call(y) }
      end
    elsif x.is_a?(String) && consts[x]
      consts[x]
    else
      x
    end
  end
  folded = subst.call(children)
  # an index by a constant is an offset of the base
  fold_index = lambda do |x|
    return x unless x.is_a?(Array)
    if head(x) == "index" && x.length == 4 && const_form?(x[2]) && int_text?(x[2][2])
      ["offset", fold_index.call(x[1]), (x[2][2].to_i * x[3].to_i).to_s]
    else
      x.map { |y| fold_index.call(y) }
    end
  end
  fold_index.call(folded)
end

# ---- counted loops with a small constant trip count (--sroa) ----------------------------------------------------------------
# The front end's `for` loop: (loop (body PREFIX... (if C (then) (else (break))) REST...) (step LOAD OP STORE)). A loop whose
# condition C compares the counter (a load of a scalar slot in PREFIX) with a constant (lt, le, gt, ge, signed or unsigned, ne,
# eq, the counter on either side), whose counter starts at a constant K (the last store before the loop, with no other store to
# it in between), is stepped by a constant (wadd, wsub, wmul, cshl, cshr), is not stored anywhere else in the loop and has its
# address used only by loads and stores, and whose body has no other break or continue, is unrolled: the counter's values are
# computed from K until C is false, and one copy of PREFIX, REST and the step per value, each with its own names, replaces the
# loop (at most UNROLL_MAX copies). The counter's stores keep its value in each copy. A loop that runs no trip is PREFIX alone
# (the test runs once), and so is the last test after the trips (dropped when PREFIX is only lets without a call).
UNROLL_MAX = 4
UNROLL_CMP = { "lt.s" => :<, "lt.u" => :<, "le.s" => :<=, "le.u" => :<=, "gt.s" => :>, "gt.u" => :>, "ge.s" => :>=,
               "ge.u" => :>=, "eq" => :==, "ne" => :!= }.freeze
UNROLL_SWAP = { :< => :>, :<= => :>=, :> => :<, :>= => :<=, :== => :==, :!= => :!= }.freeze
UNROLL_INT = { "int" => [32, true], "unsigned_int" => [32, false], "long" => [64, true], "unsigned_long" => [64, false],
               "long_long" => [64, true], "unsigned_long_long" => [64, false] }.freeze

def stores_slot?(x, name)
  all_forms(x).any? { |sf| head(sf) == "store" && sf.length >= 3 && sf[2].is_a?(String) && sf[2].start_with?("$\"") && unq(sf[2]) == name }
end

# A break or continue that leaves the loop around x: one inside a nested loop belongs to that loop, and a break inside a
# switch leaves the switch (an inlined early-returning callee is a nested loop, expand_call).
def has_jump?(x, in_switch = false)
  return false unless x.is_a?(Array)
  return true if head(x) == "continue" || (head(x) == "break" && !in_switch)
  return false if head(x) == "loop"
  in_switch ||= head(x) == "switch"
  x.any? { |y| has_jump?(y, in_switch) }
end

def has_label?(x)
  return false unless x.is_a?(Array)
  return true if head(x) == "label"

  x.any? { |y| has_label?(y) }
end

def rename_copy(stmts, counter)
  defined = {}
  all_forms(stmts).each { |sf| defined[sf[1]] = true if head(sf) == "let" && sf[1].is_a?(String) }
  map = {}
  defined.each_key { |n| counter[:n] += 1; map[n] = "%#{counter[:n]}" }
  ren = lambda do |x|
    if x.is_a?(Array)
      x.map { |y| ren.call(y) }
    elsif x.is_a?(String) && map[x]
      map[x]
    else
      x
    end
  end
  ren.call(stmts)
end

def unroll_no(k)
  $stderr.write("unroll: refused at #{k}\n") if $sroa_debug
  nil
end

# The slots whose address is used other than as the address of a load or store (a call argument, an offset, a stored value):
# a store through that use may change a loop counter, so such a slot is never one.
def unroll_escaped_slots(children)
  total = Hash.new(0)
  direct = Hash.new(0)
  walk = lambda do |x|
    if x.is_a?(Array)
      h = x[0]
      if (h == "load" || h == "store") && x.length >= 3 && x[2].is_a?(String) && x[2].start_with?("$\"")
        direct[x[2]] += 1
      end
      x.each { |y| walk.call(y) }
    elsif x.is_a?(String) && x.start_with?("$\"")
      total[x] += 1
    end
  end
  walk.call(children)
  esc = {}
  total.each { |a, n| esc[unq(a)] = true if n != direct[a] }
  esc
end

# The integer constant of (const T N) with T the counter's type, or nil.
def unroll_const(x, t)
  const_form?(x) && x[1] == t && int_text?(x[2]) ? x[2].to_i : nil
end

# v in the range of the counter type, or nil.
def unroll_fit(v, t)
  bits, signed = UNROLL_INT[t]
  lo = signed ? -(1 << (bits - 1)) : 0
  hi = signed ? (1 << (bits - 1)) - 1 : (1 << bits) - 1
  v >= lo && v <= hi ? v : nil
end

# v converted to the integer type t.
def unroll_conv(v, t)
  bits, signed = UNROLL_INT[t]
  v &= (1 << bits) - 1
  signed && v >= (1 << (bits - 1)) ? v - (1 << bits) : v
end

# The counter's next value: OP of the step on v and the constant c, nil when it leaves the type's range or a shift count is not
# in [0, width) (a wrap or a trap is left to the loop).
def unroll_step(op, v, c, t)
  bits = UNROLL_INT[t][0]
  r = case op
      when "wadd", "nadd" then v + c
      when "wsub", "nsub" then v - c
      when "wmul", "nmul" then v * c
      when "cshl" then c >= 0 && c < bits ? v << c : nil
      when "cshr" then c >= 0 && c < bits ? v >> c : nil
      end
  r && unroll_fit(r, t)
end

def try_unroll(list, i, counter, escaped = {})
  loop_s = list[i]
  body = loop_s[1].drop(1)
  step = loop_s[2].drop(1)
  j = body.index { |x| head(x) == "if" && x.length == 4 && x[2] == ["then"] && x[3] == ["else", ["break"]] }
  return unroll_no(1) if j.nil?
  prefix = body[0...j]
  suffix = body[(j + 1)..-1]
  suffix = without_continue(suffix) || suffix if $sroa_split && cf_leaves?(suffix, ["continue"])
  return unroll_no(2) if has_jump?(prefix) || has_jump?(suffix) || has_jump?(step)
  # a label in the body would be defined once per copy (a `goto fail` into the loop from its own error path, QuickJS)
  return unroll_no(2) if has_label?(prefix) || has_label?(suffix) || has_label?(step)
  cond = body[j][1]
  cdef = prefix.find { |x| head(x) == "let" && x[1] == cond }
  return unroll_no(3) unless cdef && cdef.length == 4 && UNROLL_CMP.key?(head(cdef[3])) && cdef[3].length == 4 &&
                             UNROLL_INT.key?(cdef[3][1])
  ty = cdef[3][1]
  cmp = UNROLL_CMP[head(cdef[3])]
  if (bound = unroll_const(cdef[3][3], ty)) && cdef[3][2].is_a?(String)
    xname = cdef[3][2]
  elsif (bound = unroll_const(cdef[3][2], ty)) && cdef[3][3].is_a?(String)
    xname = cdef[3][3]
    cmp = UNROLL_SWAP[cmp]   # K OP x is x OP' K
  else
    return unroll_no(3)
  end
  xdef = prefix.find { |x| head(x) == "let" && x[1] == xname }
  # the counter compared in another integer type (`for (int i = 0; i < 3u; i++)`)
  cty = ty
  if xdef && xdef.length == 4 && xdef[2] == cty && head(xdef[3]) == "iconv" && xdef[3].length == 3 && xdef[3][1] == cty
    xdef = prefix.find { |x| head(x) == "let" && x[1] == xdef[3][2] }
    ty = xdef[2] if xdef && UNROLL_INT.key?(xdef[2])
  end
  return unroll_no(4) unless xdef && xdef.length == 4 && xdef[2] == ty && head(xdef[3]) == "load" && xdef[3].length == 3 &&
                             xdef[3][1] == ty && xdef[3][2].is_a?(String) && xdef[3][2].start_with?("$\"")
  slot = unq(xdef[3][2])
  # the step: (let V T (load T SLOT)) (let W T (OP T V (const T C))) (store T SLOT W), or (store T SLOT (OP T V (const T C)))
  sop = nil
  if step.length == 3 && head(step[0]) == "let" && step[0].length == 4 && head(step[0][3]) == "load" && step[0][3][2] == xdef[3][2] &&
     head(step[1]) == "let" && step[1].length == 4 && head(step[2]) == "store" && step[2].length == 4 && step[2][2] == xdef[3][2] &&
     step[2][3] == step[1][1]
    sop = step[1][3]
  elsif step.length == 2 && head(step[0]) == "let" && step[0].length == 4 && head(step[0][3]) == "load" && step[0][3][2] == xdef[3][2] &&
        head(step[1]) == "store" && step[1].length == 4 && step[1][2] == xdef[3][2]
    sop = step[1][3]
  end
  return unroll_no(5) unless sop && %w[wadd wsub wmul nadd nsub nmul cshl cshr].include?(head(sop)) && sop.length == 4 && sop[1] == ty &&
                             sop[2] == step[0][1] && (sc = unroll_const(sop[3], ty)) && step[0][2] == ty && step[0][3][1] == ty &&
                             (step.length == 2 || step[2][1] == ty) && (step.length == 3 || step[1][1] == ty)
  return unroll_no(6) if stores_slot?(prefix, slot) || stores_slot?(suffix, slot) || escaped[slot]
  # the counter's value before the loop: the last store to it, with no other store in between
  k0 = nil
  (i - 1).downto(0) do |p|
    st = list[p]
    if head(st) == "store" && st.length == 4 && st[2].is_a?(String) && st[2].start_with?("$\"") && unq(st[2]) == slot
      return unroll_no(7) unless st[1] == ty && (k0 = unroll_const(st[3], ty)) && unroll_fit(k0, ty)
      break
    end
    return unroll_no(8) if stores_slot?(st, slot)
  end
  return unroll_no(9) if k0.nil?
  # the trips: the counter's values while the test holds
  trip = 0
  v = k0
  while unroll_conv(v, cty).send(cmp, bound)
    trip += 1
    return unroll_no(10) if trip > UNROLL_MAX
    v = unroll_step(head(sop), v, sc, ty)
    return unroll_no(12) if v.nil?
  end
  if $unroll_limit && (!$unroll_cap_in || $sroa_fn.include?($unroll_cap_in))
    return unroll_no(11) if $unroll_done >= $unroll_limit
    $unroll_done += 1
  end
  copies = []
  trip.times do
    copies.concat(rename_copy(prefix + suffix + step, counter))
  end
  # the last test: its statements run once more (only lets of values, without a call, can go)
  pure = prefix.all? { |x| head(x) == "let" && x.length == 4 && count_heads(x[3], "call") == 0 }
  copies.concat(rename_copy(prefix, counter)) unless pure
  copies
end

def unroll_list!(list, counter, escaped = {})
  i = 0
  while i < list.length
    s = list[i]
    if head(s) == "loop" && s.length == 3
      rep = try_unroll(list, i, counter, escaped)
      if rep
        list[i, 1] = rep
        i += rep.length
        next
      end
    end
    unroll_list!(s, counter, escaped) if s.is_a?(Array)
    i += 1
  end
  list
end

# 8: an unrolled loop's copies are walked in the next round, so a nest of loops unrolls one level per round (with 4 rounds the
# deep nests of the mmvq kernels stopped half unrolled); the rounds end as soon as one changes nothing
SROA_ROUNDS = 8

# A pointer slot whose stores are all addresses made from one of the registers roots (a reference parameter of an inlined
# function bound to `plan.views[i]`), and whose every load follows one of the stores in its statement list, before the next
# (the copies of an unrolled loop store the same slot again): the loads are the addresses.
def forward_address_slots(children, roots)
  from = {}
  roots.each_key { |k| from[k] = true }
  total = Hash.new(0)
  good = {}    # slot => every store seen is of such an address
  forms = all_forms(children)
  forms.each do |x|
    x.each { |y| total[y] += 1 if y.is_a?(String) && y.start_with?("$\"") }
    next unless head(x) == "let" && x.length == 4
    e = x[3]
    base = e.is_a?(String) ? e : (head(e) == "bitcast" ? e[2] : (%w[offset index].include?(head(e)) ? e[1] : nil))
    from[x[1]] = true if base.is_a?(String) && from[base]
  end
  forms.each { |x| from.delete(x[1]) if head(x) == "set" }   # a register that changes: a load may come after the change
  forms.each do |x|
    next unless head(x) == "store" && x.length == 4 && x[2].is_a?(String) && x[2].start_with?("$\"")
    ok = x[3].is_a?(String) && from[x[3]] && head(unqualified(x[1])) == "ptr"
    good[x[2]] = ok && good.fetch(x[2], true) ? true : false
  end
  good.delete_if { |_, ok| !ok }
  return children if good.empty?
  covered = Hash.new(0)   # slot => its stores, and the loads after them
  value = {}   # the register of a load's let => the address it is
  # the loads of the slots in x, and whether x stores one of them
  loads_in = lambda do |x, loads, stored|
    x.each do |y|
      next unless y.is_a?(Array)
      if head(y) == "let" && y.length == 4 && head(y[3]) == "load" && y[3].length == 3 && good[y[3][2]]
        loads << [y[1], y[3][2]]
      elsif head(y) == "store" && good[y[2]]
        stored[y[2]] = true
      else
        loads_in.call(y, loads, stored)
      end
    end
  end
  memo = IdentityMap.new
  list_of = lambda do |l|
    current = {}
    l.each do |x|
      next unless x.is_a?(Array)
      if head(x) == "store" && good[x[2]]
        current[x[2]] = x[3]
        covered[x[2]] += 1
        next
      end
      got = memo[x] ||= begin
        loads = []
        stored = {}
        loads_in.call([x], loads, stored)
        [loads, stored]
      end
      got[1].each_key { |slot| current.delete(slot) }
      got[0].each do |reg, slot|
        next unless current[slot] && !value.key?(reg)
        value[reg] = current[slot]
        covered[slot] += 1
      end
      list_of.call(x) unless got[0].empty? && got[1].empty?
    end
  end
  list_of.call(children)
  good.delete_if { |slot, _| covered[slot] != total[slot] }
  return children if good.empty?
  walk = lambda do |x|
    out = []
    x.each do |y|
      if !y.is_a?(Array)
        out << y
      elsif head(y) == "let" && y.length == 4 && head(y[3]) == "load" && y[3].length == 3 && good[y[3][2]]
        out << ["let", y[1], y[2], ["bitcast", y[2], value[y[1]]]]
      elsif !(head(y) == "store" && good[y[2]])
        out << walk.call(y)
      end
    end
    out
  end
  walk.call(children)
end

# --device-module: an inline asm whose output is a part of a struct slot (ex2.approx.f16x2 into the word of a half2) writes a
# scalar slot, which is then stored there: the scalar replacement knows stores, not asm operands.
def asm_outputs_to_scalars(children, aggregates, counter)
  return children unless all_forms(children).any? { |x| head(x) == "ptx-asm" }
  inside = aggregates.dup
  all_forms(children).each do |x|
    next unless head(x) == "let" && x.length == 4 && x[3].is_a?(Array)
    base = head(x[3]) == "bitcast" ? x[3][2] : (head(x[3]) == "offset" ? x[3][1] : nil)
    inside[x[1]] = true if base.is_a?(String) && inside[base]
  end
  new_slots = []
  walk = lambda do |l|
    out = []
    l.each do |x|
      if !x.is_a?(Array)
        out << x
        next
      elsif head(x) != "ptx-asm"
        out << walk.call(x)
        next
      end
      after = []
      asm = x.map do |o|
        next o unless head(o) == "opnd" && o.length == 4 && o[1] != "in" && inside[o[2]] && (n = scalar_size_of(o[3]))
        counter[:n] += 2
        name = "\"asm.#{counter[:n]}\""
        new_slots << ["slot", name, o[3], n.to_s, n.to_s]
        if o[1] == "inout"
          counter[:n] += 1
          out << ["let", "%#{counter[:n]}", o[3], ["load", o[3], o[2]]] << ["store", o[3], "$" + name, "%#{counter[:n]}"]
          counter[:n] += 1
        end
        after << ["let", "%#{counter[:n]}", o[3], ["load", o[3], "$" + name]] << ["store", o[3], o[2], "%#{counter[:n]}"]
        ["opnd", o[1], "$" + name, o[3]]
      end
      out << asm
      out.concat(after)
    end
    out
  end
  out = walk.call(children)
  return children if new_slots.empty?
  first = out.index { |f| head(f) == "slot" } || 0
  out[0...first] + new_slots + out[first..-1]
end

# --device-module: neighbouring stores of constant 16-bit pieces into one aligned word of an aggregate slot are one 32-bit store
# (EDG zeroes a half2 member lane by lane before its constructor runs). Everything else reads and writes a half2 as its word,
# so these stores alone would split it into two 16-bit fields (split_fields) for the whole function.
def merge_lane_stores(children, sizes, aligns, counter)
  at = {}
  sizes.each_key { |s| at[s] = [s, 0] }
  all_forms(children).each do |x|
    next unless head(x) == "let" && x.length == 4 && x[3].is_a?(Array)
    e = x[3]
    b = head(e) == "bitcast" ? at[e[2]] : (head(e) == "offset" ? at[e[1]] : nil)
    at[x[1]] = [b[0], b[1] + (head(e) == "offset" ? e[2].to_i : 0)] if b
  end
  half = lambda do |x|
    next nil unless head(x) == "store" && x.length == 4 && at[x[2]]
    t = unqualified(x[1])
    next nil unless (t == "unsigned_short" || t == "short") && head(x[3]) == "const" && x[3][2].is_a?(String)
    v = x[3][2]
    next nil unless v.match?(/\A-?(0x[0-9a-fA-F]+|[0-9]+)\z/)
    [at[x[2]], (v.include?("0x") ? v.to_i(16) : v.to_i) & 0xffff]
  end
  walk = lambda do |l|
    out = []
    i = 0
    while i < l.length
      x = l[i]
      a = x.is_a?(Array) ? half.call(x) : nil
      j = i + 1
      j += 1 while a && j < l.length && head(l[j]) == "let" && l[j].length == 4 && %w[offset bitcast].include?(head(l[j][3]))
      b = a && j < l.length ? half.call(l[j]) : nil
      if b && b[0][0] == a[0][0] && (b[0][1] - a[0][1]).abs == 2 && [a[0][1], b[0][1]].min % 4 == 0 && aligns[a[0][0]].to_i >= 4
        lo, hi = a[0][1] < b[0][1] ? [a, b] : [b, a]
        q = "%#{counter[:n] += 1}"
        out.concat(l[(i + 1)...j])
        out << ["let", q, ["ptr", "unsigned_int"], ["offset", a[0][0], lo[0][1].to_s]]
        out << ["store", "unsigned_int", q, ["const", "unsigned_int", (lo[1] | (hi[1] << 16)).to_s]]
        i = j + 1
        next
      end
      out << (x.is_a?(Array) ? walk.call(x) : x)
      i += 1
    end
    out
  end
  walk.call(children)
end

# --device-module: a copy between memory and a part of a struct slot (a memcpy of a row into a member) is loads and stores of
# its words, which the scalar replacement splits the object at.
def partial_copies_to_words(children, sizes, counter)
  at = {}
  sizes.each_key { |s| at[s] = [s, 0] }
  all_forms(children).each do |x|
    next unless head(x) == "let" && x.length == 4 && x[3].is_a?(Array)
    e = x[3]
    b = head(e) == "bitcast" ? at[e[2]] : (head(e) == "offset" ? at[e[1]] : nil)
    at[x[1]] = [b[0], b[1] + (head(e) == "offset" ? e[2].to_i : 0)] if b
  end
  walk = lambda do |l|
    out = []
    l.each do |x|
      if !x.is_a?(Array)
        out << x
        next
      end
      unless head(x) == "copy" && x.length >= 5
        out << walk.call(x)
        next
      end
      d = at[x[2]]
      s = at[x[3]]
      o = d || s
      n = x[1].to_i
      if o.nil? || (d && s) || n == sizes[o[0]] || n > 64 || x[4].to_i < 2
        out << walk.call(x)
        next
      end
      k = 0
      while k < n
        c = [8, 4, 2, 1].find { |z| z <= x[4].to_i && k % z == 0 && k + z <= n }
        t = SPLIT_INT[c]
        q = "%#{counter[:n] + 1}"
        v = "%#{counter[:n] + 2}"
        w = "%#{counter[:n] + 3}"
        counter[:n] += 3
        out << ["let", q, ["ptr", t], ["offset", x[3], k.to_s]] << ["let", v, t, ["load", t, q]]
        out << ["let", w, ["ptr", t], ["offset", x[2], k.to_s]] << ["store", t, w, v]
        k += c
      end
    end
    out
  end
  walk.call(children)
end

# --device-module: an element of a const global table read at a constant place (`SH_C3[1]` once the index is known) is its
# initial value: nothing may write a const object. pathb-ptx-emit would load it from constant or global memory, by its
# generic address. Only tables with a const type, whose every form is known (a __constant__ variable has a mark: the host may
# set it), and elements with a scalar initial value of the type read.
$const_tables = {}   # @"name" => { offset => [type, its constant] }

def const_tables(forms)
  tables = {}
  forms.each do |f|
    next unless head(f) == "global" && f.length >= 5 && head(f[2]) == "const"
    rest = f.drop(5)
    init = rest.find { |x| head(x) == "init" }
    next if init.nil? || rest.any? { |x| !%w[static init].include?(head(x)) }
    fields = {}
    init.drop(1).each { |x| fields[x[1].to_i] = [unqualified(x[2]), x[3]] if head(x) == "scalar" && x.length == 4 && const_form?(x[3]) }
    tables["@" + f[1]] = fields unless fields.empty?
  end
  tables
end

def fold_const_tables(children)
  return children if $const_tables.empty?
  at = {}     # register => [table, offset]
  sets = {}
  forms = all_forms(children)
  forms.each { |x| sets[x[1]] = true if head(x) == "set" }
  place = lambda { |a| a.is_a?(String) ? ($const_tables[a] ? [a, 0] : at[a]) : nil }
  forms.each do |x|
    next unless head(x) == "let" && x.length == 4 && !sets[x[1]]
    e = x[3]
    if e.is_a?(String) || head(e) == "bitcast"
      b = place.call(e.is_a?(String) ? e : e[2])
      at[x[1]] = b if b
    elsif head(e) == "offset" && (b = place.call(e[1]))
      at[x[1]] = [b[0], b[1] + e[2].to_i]
    elsif head(e) == "load" && e.length == 3 && (b = place.call(e[2]))
      v = $const_tables[b[0]][b[1]]
      x[3] = copy_form(v[1]) if v && v[0] == unqualified(e[1])
    end
  end
  children
end

# --device-module: control flow that constants decide. A switch on a constant (an inlined `operator[]` that chooses a member by
# index, called with an unrolled loop's counter) is the statements of its case, an if on a constant is its arm, and a loop
# whose body runs once and leaves (the inliner's way to return from the middle of a function) is its body. The slots that the
# other cases address are then no longer addressed there. A switch or a loop whose breaks are not the last statement of the
# taken path stays, and so does anything whose dropped part has a label.
CF_LOOPS = %w[loop switch].freeze

# Whether x has a statement of kinds that leaves the loop or switch around x.
def cf_leaves?(x, kinds)
  return false unless x.is_a?(Array)
  return true if kinds.include?(x[0])
  return false if x[0] == "loop"
  k = x[0] == "switch" ? kinds - ["break"] : kinds
  x.any? { |y| cf_leaves?(y, k) }
end

def cf_has?(x, names)
  x.is_a?(Array) && (names.include?(x[0]) || x.any? { |y| cf_has?(y, names) })
end

# The statements of list up to the break that ends them, without it: [statements, whether there was one], or nil.
def cf_to_break(list)
  out = []
  list.each do |x|
    next if %w[case default].include?(head(x))
    return [out, true] if head(x) == "break"
    unless cf_leaves?(x, ["break"])
      out << x
      next
    end
    return nil unless head(x) == "block"
    inner = cf_to_break(x.drop(1))
    return nil if inner.nil?
    return [out + inner[0], true] if inner[1]
    return nil
  end
  [out, false]
end

# The statements that x, a statement whose own parts are folded, is; nil when it stays.
def cf_folded(x)
  case head(x)
  when "if"
    return nil unless const_form?(x[1]) && int_text?(x[1][2])
    side = x[1][2].to_i == 0 ? "else" : "then"
    return nil if x.drop(2).any? { |a| head(a) != side && cf_has?(a, %w[label case default]) }
    arm = x.drop(2).find { |a| head(a) == side }
    arm ? arm.drop(1) : []
  when "switch"
    return nil unless const_form?(x[1]) && int_text?(x[1][2]) && x.length == 3 && head(x[2]) == "body"
    list = x[2].drop(1)
    list = list[0].drop(1) while list.length == 1 && head(list[0]) == "block"
    return nil if cf_has?(list, %w[label])
    from = nil
    other = nil
    list.each_with_index do |y, i|
      if head(y) == "case"
        return nil unless y.length == 2 && const_form?(y[1]) && int_text?(y[1][2])
        from ||= i if y[1][2].to_i == x[1][2].to_i
      elsif head(y) == "default"
        other = i
      elsif cf_case_inside?(y)
        return nil
      end
    end
    from ||= other
    return [] if from.nil?
    got = cf_to_break(list.drop(from))
    got && got[0]
  when "loop"
    body = x.drop(1).find { |y| head(y) == "body" }
    return nil if body.nil? || cf_has?(x.drop(1).reject { |y| y.equal?(body) }, %w[label])
    got = cf_to_break(body.drop(1))
    got && got[1] && !got[0].any? { |y| cf_leaves?(y, %w[break continue]) } ? got[0] : nil
  end
end

# --device-module: a loop body's statements list with each `continue` of the loop as structure: what follows an if whose arm
# ends in a continue goes into the other arm. The copies of an unrolled loop's body then follow each other without a jump.
# nil when a continue is anywhere else (in a switch, or in an arm that may also fall out of the if).
def without_continue(list)
  list.each_with_index do |x, i|
    next unless cf_leaves?(x, ["continue"])
    rest = list.drop(i + 1)
    case head(x)
    when "continue" then return list.take(i)
    when "block"
      got = without_continue(x.drop(1) + rest)
      return got && list.take(i) + got
    when "if"
      arms = %w[then else].map { |s| (x.drop(2).find { |a| head(a) == s } || [s]).drop(1) }
      ends = arms.map { |a| cf_ends_in_continue?(a) }
      return nil unless ends[0] || ends[1]
      arms = arms.each_with_index.map { |a, k| without_continue(ends[k] ? a : a + rest) }
      return nil if arms.any? { |a| a.nil? }
      return list.take(i) + [["if", x[1], ["then"] + arms[0], ["else"] + arms[1]]]
    else return nil
    end
  end
  list
end

# Whether every path through the statements of list ends in a continue of the loop around it.
def cf_ends_in_continue?(list)
  x = list.last
  case head(x)
  when "continue" then true
  when "block" then cf_ends_in_continue?(x.drop(1))
  when "if" then x.length == 4 && cf_ends_in_continue?(x[2].drop(1)) && cf_ends_in_continue?(x[3].drop(1))
  else false
  end
end

# A case label of the switch around x, inside x.
def cf_case_inside?(x)
  return false unless x.is_a?(Array) && head(x) != "switch"
  %w[case default].include?(head(x)) || x.any? { |y| cf_case_inside?(y) }
end

def fold_constant_control(x)
  return x unless x.is_a?(Array)
  return x if %w[slot params let set store load].include?(head(x))
  out = []
  x.each do |y|
    z = fold_constant_control(y)
    got = %w[if switch loop].include?(head(z)) ? cf_folded(z) : nil
    got ? out.concat(got) : out << z
  end
  # what follows a statement that leaves the list is not reached
  at = out.index { |y| %w[break continue return].include?(head(y)) }
  if at && at + 1 < out.length && !cf_has?(out.drop(at + 1), %w[label case default])
    out = out.take(at + 1)
  end
  out
end

# --device-module: an address chosen by a branch and read once, right after it (`last_T = cond ? earlier_T : last_T` of a
# struct: both arms set a pointer register and the struct is copied from it). The arms copy the object into a slot of its own
# instead, and the read is of that slot, so the objects' addresses are not values and they can live in registers.
def value_of_chosen_address(children, counter)
  uses = Hash.new(0)
  sets = Hash.new(0)
  types = {}
  all_forms(children).each do |x|
    x.each { |y| uses[y] += 1 if y.is_a?(String) && y.start_with?("%") }
    sets[x[1]] += 1 if head(x) == "set" && x.length == 3 && x[2].is_a?(String)
    types[x[1]] = unqualified(x[2][1]) if head(x) == "let" && x.length == 4 && head(x[2]) == "ptr" && head(x[3]) == "null"
  end
  types.delete_if { |k, t| sets[k] == 0 || uses[k] != sets[k] + 2 || head(t) != "struct" }   # its let, its sets and the copy
  return children if types.empty?
  new_slots = []
  # the sets of register reg that x ends with, on each of its paths: nothing runs after them that could change the object
  last_sets = lambda do |x, reg|
    next 0 unless x.is_a?(Array)
    next 1 if head(x) == "set" && x[1] == reg
    if head(x) == "if"
      n = 0
      x.drop(2).each { |arm| n += last_sets.call(arm.last, reg) if arm.is_a?(Array) }
      next n
    end
    head(x) == "block" ? last_sets.call(x.last, reg) : 0
  end
  chosen = {}   # register => [slot atom, size, align]
  scan = lambda do |l|
    l.each_with_index do |x, i|
      next unless x.is_a?(Array)
      if head(x) == "copy" && x.length >= 5 && types[x[3]]
        k = i - 1
        k -= 1 while k > 0 && (head(l[k]) == "nonnull" || (head(l[k]) == "let" && head(l[k][3]) != "call"))
        if head(l[k]) == "if" && last_sets.call(l[k], x[3]) == sets[x[3]]
          counter[:n] += 1
          name = "\"chosen.#{counter[:n]}\""
          new_slots << ["slot", name, types[x[3]], x[1], x[4]]
          chosen[x[3]] = ["$" + name, x[1], x[4]]
        end
      end
      scan.call(x)
    end
  end
  scan.call(children)
  return children if chosen.empty?
  walk = lambda do |x|
    out = []
    x.each do |y|
      if !y.is_a?(Array)
        out << (chosen[y] ? chosen[y][0] : y)
      elsif head(y) == "let" && chosen[y[1]]
        next
      elsif head(y) == "set" && chosen[y[1]]
        c = chosen[y[1]]
        out << ["copy", c[1], c[0], y[2], c[2]]
      else
        out << walk.call(y)
      end
    end
    out
  end
  out = walk.call(children)
  first = out.index { |f| head(f) == "slot" } || 0
  out[0...first] + new_slots + out[first..-1]
end

# --device-module: an element of a local array at an index known only when it runs, but one of a few constants (`c[pair]`
# with pair = (j >> 1) & 1): each of the elements it may be is loaded and the index chooses, so that the array can live in
# registers. In a GPU's thread memory the one load costs far more. Only for reads; at most INDEX_VALUES values.
INDEX_VALUES = 4

def select_small_indexes(children, counter)
  sizes = {}
  children.each { |f| sizes["$#{f[1]}"] = f[3].to_i if head(f) == "slot" && %w[struct array].include?(head(unqualified(f[2]))) }
  return children if sizes.empty?
  forms = all_forms(children)
  return children unless forms.any? { |x| head(x) == "index" && x[2].is_a?(String) }
  defs = {}
  stores = {}
  odd = {}    # registers that a set changes, and slots with a use that is not a load or a store
  forms.each do |x|
    case head(x)
    when "let" then defs[x[1]] = x if x.length == 4
    when "set" then odd[x[1]] = true
    end
    if head(x) == "store" && x.length == 4 && x[2].is_a?(String) && x[2].start_with?("$\"")
      (stores[x[2]] ||= []) << x[3]
    end
    x.each_with_index { |y, i| odd[y] = true if y.is_a?(String) && y.start_with?("$\"") && !(i == 2 && (head(x) == "load" || head(x) == "store")) }
  end
  memo = {}
  few = lambda { |v| v && (v = v.uniq).length <= INDEX_VALUES ? v : nil }
  values = nil
  values = lambda do |a|
    next (int_text?(a[2]) ? [a[2].to_i] : nil) if const_form?(a)
    next nil unless a.is_a?(String) && !odd[a]
    next memo[a] if memo.key?(a)
    memo[a] = nil   # a value that depends on itself (a loop's counter) is unknown
    if a.start_with?("$")
      all = []
      (stores[a] || []).each { |v| w = all && values.call(v); all = w ? all + w : nil }
      next memo[a] = all && !all.empty? ? few.call(all) : nil
    end
    d = defs[a]
    next nil unless d && (UNROLL_INT.key?(d[2]) || d[2] == "bool")
    next memo[a] = [0, 1] if d[2] == "bool"
    e = d[3]
    memo[a] =
      if e.is_a?(String) || const_form?(e)
        values.call(e)
      elsif head(e) == "load" && e.length == 3
        values.call(e[2])
      elsif head(e) == "iconv" && e.length == 3
        v = values.call(e[2])
        v && v.all? { |n| n >= 0 && n < 1 << 31 } ? v : nil
      elsif e.length == 4 && %w[and or wadd nadd wsub nsub wmul nmul cshl cshr].include?(head(e))
        x = values.call(e[2])
        y = values.call(e[3])
        if head(e) == "and" && (x.nil? || y.nil?)
          m = x || y
          m && m.length == 1 && m[0] >= 0 && m[0] < 256 ? few.call((0..m[0]).select { |n| n & m[0] == n }) : nil
        elsif x && y
          got = []
          x.each do |p|
            y.each do |q|
              got << case head(e)
                     when "and" then p & q
                     when "or" then p | q
                     when "wadd", "nadd" then p + q
                     when "wsub", "nsub" then p - q
                     when "wmul", "nmul" then p * q
                     when "cshl" then q >= 0 && q < 31 ? p << q : -1
                     else q >= 0 && q < 31 && p >= 0 ? p >> q : -1
                     end
            end
          end
          got.all? { |n| n >= 0 && n < 1 << 31 } ? few.call(got) : nil
        end
      end
  end
  # the addresses into a slot, and those made from a chosen element: register => [slot, offset] or [slot, offset, index]
  at = {}
  base_at = lambda { |a| a.is_a?(String) ? (sizes[a] ? [a, 0] : at[a]) : nil }
  chosen = {}
  forms.each do |x|
    next unless head(x) == "let" && x.length == 4 && x[3].is_a?(Array) && !odd[x[1]]
    e = x[3]
    case head(e)
    when "offset"
      b = base_at.call(e[1])
      at[x[1]] = [b[0], b[1] + e[2].to_i, b[2]] if b
    when "bitcast"
      b = base_at.call(e[2])
      at[x[1]] = b if b
    when "index"
      b = base_at.call(e[1])
      v = b && b[2].nil? && e[2].is_a?(String) ? values.call(e[2]) : nil
      if v && v.length > 1 && defs[e[2]] && UNROLL_INT.key?(defs[e[2]][2])
        chosen[x[1]] = [e[2], defs[e[2]][2], v, e[3].to_i]
        at[x[1]] = [b[0], b[1], x[1]]
      end
    end
  end
  return children if chosen.empty?
  # every use of a chosen address is a load, a nonnull, the source of a copy, or a step to another address
  bad = {}
  check = lambda do |x|
    x.each_with_index do |y, i|
      if y.is_a?(Array)
        check.call(y)
      elsif at[y] && at[y][2]
        h = head(x)
        ok = (h == "let" && i == 1) || (h == "load" && x.length == 3 && i == 2) || h == "nonnull" || (h == "offset" && i == 1) ||
             (h == "bitcast" && i == 2) || (h == "copy" && i == 3 && x.length >= 5 && x[1].to_i <= 32 && sizes[x[2]] == x[1].to_i)
        bad[at[y][2]] = true unless ok
      end
    end
  end
  check.call(children)
  fits = lambda do |b, n|
    c = b && b[2] && !bad[b[2]] ? chosen[b[2]] : nil
    c && n > 0 && c[2].all? { |v| b[1] + v * c[3] + n <= sizes[b[0]] } ? c : nil
  end
  forms.each do |x|
    n = head(x) == "load" && x.length == 3 ? scalar_size_of(x[1]).to_i : (head(x) == "copy" ? x[1].to_i : nil)
    b = n && at[head(x) == "load" ? x[2] : x[3]]
    bad[b[2]] = true if b && b[2] && !fits.call(b, n)
  end
  fresh = lambda do
    counter[:n] += 1
    "%#{counter[:n]}"
  end
  pick = lambda do |v, t, b, out|   # v = the value of type t at the chosen address b
    idx, it, vals, size = chosen[b[2]]
    loaded = vals.map do |n|
      q = fresh.call
      x = fresh.call
      out << ["let", q, ["ptr", t], ["offset", b[0], (b[1] + n * size).to_s]] << ["let", x, t, ["load", t, q]]
      x
    end
    out << ["let", v, t, loaded[0]]
    (1...vals.length).each do |k|
      c = fresh.call
      out << ["let", c, "bool", ["eq", it, idx, ["const", it, vals[k].to_s]]] << ["if", c, ["then", ["set", v, loaded[k]]], ["else"]]
    end
  end
  walk = lambda do |l|
    out = []
    l.each do |x|
      b = nil
      if !x.is_a?(Array)
        out << x
      elsif head(x) == "let" && at[x[1]] && at[x[1]][2] && !bad[at[x[1]][2]]
        next
      elsif head(x) == "nonnull" && (b = at[x[1]]) && b[2] && !bad[b[2]]
        next
      elsif head(x) == "let" && head(x[3]) == "load" && (b = at[x[3][2]]) && b[2] && !bad[b[2]]
        pick.call(x[1], unqualified(x[2]), b, out)
      elsif head(x) == "copy" && (b = at[x[3]]) && b[2] && !bad[b[2]]
        w = [x[4].to_i, 8].min
        k = 0
        while k < x[1].to_i
          c = [8, 4, 2, 1].find { |z| z <= w && k + z <= x[1].to_i }
          v = fresh.call
          q = fresh.call
          pick.call(v, SPLIT_INT[c], [b[0], b[1] + k, b[2]], out)
          out << ["let", q, ["ptr", SPLIT_INT[c]], ["offset", x[2], k.to_s]] << ["store", SPLIT_INT[c], q, v]
          k += c
        end
      else
        out << walk.call(x)
      end
    end
    out
  end
  walk.call(children)
end

# --device-module: a struct slot that is only a copy of a by-value parameter (a kernel's launch arguments copied into the
# parameter of an inlined function, and that into the next one's) is the parameter itself, when nothing writes to either. What
# is left after the scalar replacement is an object it could not split, such as an array of structs indexed by a loop's counter:
# the emitter reads the parameter in place (ld.param), and a copy would be in the thread's stack memory. The addresses made
# from an object are followed through offset, index and bitcast; a load, a nonnull and the source of a copy only read it.
def forward_byval_copies(children)
  params = {}
  sizes = {}
  children.each do |c|
    c.drop(1).each { |p| params[p[1]] = true if head(p) == "param" && head(p[3]) == "byval" } if head(c) == "params"
    sizes[c[1]] = c[3] if head(c) == "slot" && c.length >= 4   # "name" => its size
  end
  return children if params.empty?
  roots = params.dup
  all_forms(children).each { |x| roots[x[2]] = true if head(x) == "copy" && x[2].is_a?(String) && x[2].start_with?("$\"") }
  # a loaded address is stored in the next inlined function's parameter: again until nothing changes
  8.times do
    before = children
    children = forward_address_slots(children, roots)
    break if children.equal?(before)
  end
  slots = {}   # $"name" => "name"
  sizes.each_key { |n| slots["$#{n}"] = n if head_type_aggregate?(children, n) }
  return children if slots.empty?
  base = {}    # a register with an address in an object => [object, offset or nil]
  params.each_key { |p| base[p] = [p, 0] }
  slots.each_key { |s| base[s] = [s, 0] }
  forms = all_forms(children)
  # the lets come before the uses of their registers, in the order of the text
  forms.each do |s|
    next unless head(s) == "let" && s.length == 4 && s[3].is_a?(Array)
    e = s[3]
    case head(e)
    when "offset" then b = base[e[1]] and base[s[1]] = [b[0], b[1] && b[1] + e[2].to_i]
    when "index" then b = base[e[1]] and base[s[1]] = [b[0], nil]
    when "bitcast" then b = base[e[2]] and base[s[1]] = b
    end
  end
  written = {}
  copies = {}   # slot => its copies [size, source]
  walk = lambda do |x|
    h = head(x)
    case h
    when "param", "slot" then next
    when "let"
      e = x[3]
      if base[x[1]] && e.is_a?(Array)   # an address made from an address: its operand is not a use
        e.each_with_index { |y, k| walk.call(y) if y.is_a?(Array) && k != 1 }
        written[base[e[2]][0]] = true if head(e) == "index" && base[e[2]]
        next
      end
      x.each { |y| walk.call(y) if y.is_a?(Array) }
      written[base[e][0]] = true if e.is_a?(String) && base[e]
      next
    when "load"
      next if x.length == 3 && x[2].is_a?(String)
    when "nonnull"
      next if x.length == 2 && x[1].is_a?(String)
    when "copy"
      d = base[x[2]]
      if d
        if slots[x[2]] && x[1] == sizes[slots[x[2]]] && base[x[3]]
          (copies[x[2]] ||= []) << base[x[3]]
        else
          written[d[0]] = true
        end
      end
      next if x[2].is_a?(String) && x[3].is_a?(String)
    end
    x.each do |y|
      if y.is_a?(Array)
        walk.call(y)
      elsif base[y]
        written[base[y][0]] = true
      end
    end
  end
  children.each { |c| walk.call(c) if c.is_a?(Array) }
  # the slots that are parts of a parameter, through other such slots
  known = {}
  params.each_key { |p| known[p] = [p, 0] unless written[p] }
  changed = true
  while changed
    changed = false
    copies.each do |s, from|
      next if known[s] || written[s] || from.length != 1
      src = known[from[0][0]]
      next if src.nil? || from[0][1].nil?
      known[s] = [src[0], src[1] + from[0][1]]
      changed = true
    end
  end
  map = {}
  known.each { |s, at| map[s] = at if slots[s] }
  return children if map.empty?
  n = max_id(children)
  lets = []
  names = {}
  map.each do |s, at|
    if at[1] == 0
      names[s] = at[0]
    else
      n += 1
      names[s] = "%#{n}"
      lets << ["let", names[s], ["ptr", "void"], ["offset", at[0], at[1].to_s]]
    end
  end
  ren = lambda do |x|
    out = []
    x.each do |y|
      if y.is_a?(Array)
        out << ren.call(y) unless head(y) == "copy" && map[y[2]]
      else
        out << (names[y] || y)
      end
    end
    out
  end
  dropped = {}
  map.each_key { |s| dropped[slots[s]] = true }
  kept = ren.call(children.reject { |c| head(c) == "slot" && dropped[c[1]] })
  first = kept.index { |c| !(c.is_a?(Array) && HEADER_HEADS.include?(head(c))) } || kept.length
  kept[0...first] + lets + kept[first..-1]
end

# Whether the slot named by the string n is a struct, a union or an array.
def head_type_aggregate?(children, n)
  s = children.find { |c| head(c) == "slot" && c[1] == n }
  %w[struct union array].include?(head(unqualified(s[2])))
end

def sroa_function_form(f)
  begin
    $sroa_split = $device_module && $sroa_split_objects
    counter = { n: max_id(f) }
    $sroa_fn = unq(f[1])
    children = f.drop(2)
    # Rounds until nothing changes (at most SROA_ROUNDS): a promoted pointer slot or a replaced aggregate makes loop counters
    # and stored addresses constant, which the next round's unrolling and promotion use.
    new_children = nil
    cand = nil
    SROA_ROUNDS.times do
      # the round's input (the passes below change the lists in place). A round whose result is its input ends the rounds, the
      # first one too: the next round would read the same text and give it again.
      before = copy_form(new_children || children)
      children = new_children if new_children
      unroll_list!(children, counter, unroll_escaped_slots(children)) if $pass_unroll && ($unroll_in.nil? || unq(f[1]).include?($unroll_in))
      children = cprop_function(children) if $pass_cprop
      children = fold_unit_index(children, {}) if $pass_fold_unit
      if $sroa_split
        children = fold_constant_control(children)
        children = fold_const_tables(children)
        aggregates = {}
        aligns = {}
        children.each do |c|
          next unless head(c) == "slot" && %w[struct array].include?(head(unqualified(c[2])))
          aggregates["$#{c[1]}"] = c[3].to_i
          aligns["$#{c[1]}"] = c[4].to_i
        end
        children = forward_address_slots(children, aggregates) unless aggregates.empty?
        children = asm_outputs_to_scalars(children, aggregates, counter) unless aggregates.empty?
        children = merge_lane_stores(children, aggregates, aligns, counter) unless aggregates.empty?
        children = value_of_chosen_address(children, counter)
        children = partial_copies_to_words(children, aggregates, counter) unless aggregates.empty?
        children = select_small_indexes(children, counter)
      end
      cand = sroa_function(children, counter)
      break unless defined_values_ok?(cand)
      new_children = cand
      break if same_text?(cand, before)
    end
    if new_children
      new_children = forward_byval_copies(new_children) if $device_module
      f.take(2) + new_children
    else
      if $sroa_debug
        dv = {}
        all_forms(cand).each { |sf| dv[sf[1]] = true if (head(sf) == "let" || head(sf) == "param" || head(sf) == "sret") && sf[1].is_a?(String) }
        miss = atoms_flat(cand).find { |a| numbered_id?(a) && !dv[a] }
        $stderr.write("pathb-ir-opt: scalar replacement of #{$sroa_fn} refused: #{miss} would lose its definition\n")
      end
      f
    end
  end
end

# The functions are independent: scripts/pathb-ir-opt-par.rb (CRuby) replaces this pass with one that shares them out among
# forked workers. This script stays serial: the closed-world builds (bc2cpp, mrbbc) compile it, and they have no fork.
# unswitch: the workers unswitch each function after its scalar replacement too (--unswitch, unswitch_function), and set
# $unswitched to the loops they unswitched; the serial pass leaves it to unswitch_pass.
def sroa_pass(forms, _jobs = 1, _unswitch = false)
  forms.map { |f| head(f) == "function" ? sroa_function_form(f) : f }
end


# The number of atoms and forms in x: the size a worker's share is balanced by.
def form_weight(x)
  n = 1
  x.each { |y| n += y.is_a?(Array) ? form_weight(y) : 1 }
  n
end

# Store-to-load forwarding on the structured IR (the last pass before the emitters): a load of a scalar that the same statement
# list has just stored, or has just loaded, becomes the value itself. A store kills every remembered value (it may write
# through a pointer to any object), and so does anything that is not a plain let, set, store or load: a call, a branch, a
# nested then/else/body/step list (which runs once, or again, from a different state). A set of a register kills the values
# that register holds and the addresses it forms.
FWD_NESTED = %w[then else body step case].freeze

def fwd_scalar?(t)
  (t.is_a?(String) && !%w[struct array union].include?(t)) || head(t) == "ptr"
end

def fwd_value?(v)
  (v.is_a?(String) && v.start_with?("%")) || head(v) == "const"
end

def fwd_kill_reg(tab, r)
  tab.delete_if { |k, e| k == r || e[1] == r }
end

def fwd_list(stmts, tab, st)
  stmts.map { |s| fwd_stmt(s, tab, st) }
end

def fwd_stmt(s, tab, st)
  return s unless s.is_a?(Array) && s[0].is_a?(String)
  h = s[0]
  return s if HEADER_HEADS.include?(h)
  case h
  when "let"
    if s.length == 4 && head(s[3]) == "load" && s[3].length == 3 && fwd_scalar?(s[2]) && show(s[3][1]) == show(s[2])
      key = show(s[3][2])
      e = tab[key]
      fwd_kill_reg(tab, s[1])
      if e && e[0] == show(s[2])
        st[:fwd] += 1
        tab[key] = [e[0], s[1]]
        return ["let", s[1], s[2], e[1]]
      end
      tab[key] = [show(s[2]), s[1]]
      return s
    end
    fwd_kill_reg(tab, s[1])
    s
  when "store"
    tab.clear
    if s.length == 4 && fwd_scalar?(s[1]) && fwd_value?(s[3])
      tab[show(s[2])] = [show(s[1]), s[3]]
    end
    s
  when "set"
    fwd_kill_reg(tab, s[1])
    s
  when "block"
    # a block runs once, in order: the values it sees are the ones before it
    [h, *fwd_list(s.drop(1), tab, st)]
  else
    tab.clear
    s.map { |c| c.is_a?(Array) && FWD_NESTED.include?(head(c)) ? [head(c), *fwd_list(c.drop(1), {}, st)] : (c.is_a?(Array) && head(c) == "block" ? fwd_stmt(c, {}, st) : c) }
  end
end

# The forwarding pass over the functions of a structured module (scripts/pathb-ir-opt.rb --forward).
def forward_pass(forms, report)
  st = { fwd: 0 }
  out = forms.map do |f|
    next f unless head(f) == "function"
    f.take(2) + fwd_list(f.drop(2), {}, st)
  end
  $stderr.write("pathb-ir-opt: forwarded #{st[:fwd]} load(s)\n") if report
  out
end

# ---- exception-handling state (--strip-eh) --------------------------------------------------------------------------------
# The front end keeps the exception-handling state in two globals: the stack of EH entries (__curr_eh_stack_entry, pushed by
# functions with cleanups or a noexcept guard) and the current cleanup region (__eh_curr_region). Only a throw reads them, and
# device code does not throw, so on the device their stores are dropped and their loads are null or 0. The pushed entries
# become slots that are written and never read, which the later passes remove.

# The landing pads go too (libstdc++ 13's less<void> and greater<void> are noexcept functions whose pad calls
# std::terminate): nothing unwinds into them, and the emitters have no form for a pad, its types or the state marks.

EH_GLOBALS = ["@\"__curr_eh_stack_entry\"", "@\"__eh_curr_region\""].freeze
EH_FORMS = %w[eh-pad eh-types eh-noexcept eh-spec-pad eh-state].freeze

def strip_eh_list(stmts, st)
  out = []
  stmts.each do |s|
    if s.is_a?(Array) && EH_FORMS.include?(head(s))
      st[:n] += 1
      next
    end
    if head(s) == "store" && EH_GLOBALS.include?(s[2])
      st[:n] += 1
      next
    end
    if head(s) == "let" && head(s[3]) == "load" && EH_GLOBALS.include?(s[3][2])
      st[:n] += 1
      out << ["let", s[1], s[2], head(s[2]) == "ptr" ? ["null", s[2]] : ["const", s[2], "0"]]
      next
    end
    out << (s.is_a?(Array) ? strip_eh_list(s, st) : s)
  end
  out
end

def strip_eh_pass(forms, report)
  st = { n: 0 }
  forms = forms.map { |f| head(f) == "function" ? strip_eh_list(f, st) : f }
  $stderr.write("pathb-ir-opt: dropped #{st[:n]} EH state access(es)\n") if report
  forms
end

# ---- EH frames of functions that cannot throw (--strip-leaf-eh) ----------------------------------------------------------
# Only a throw walks the EH stack, so the entry a function pushes (a noexcept guard, kind 6, or a cleanup frame) is never read
# when nothing the function calls can throw. libstdc++'s accessors and shared_ptr members are such functions, and each pushes and
# pops a 240-byte entry on thread-local state (and each body inlined into a caller does the same). The pass drops the entry's
# slot, its initialisation, the push and the pop, and the writes of __eh_curr_region, of every function whose calls all go to
# functions that cannot let an exception out (throwing_functions below). It leaves a function unchanged when anything else
# reads the entry (every register and slot it removes must be gone from what remains). Run before --inline the inliner copies
# the lean callee, and after it the functions whose calls were all inlined lose the frames of the bodies copied into them.

# Which functions can let an exception out (the nothrow analysis of --strip-leaf-eh). A function cannot when it is guarded (a
# noexcept function or a destructor: its entry of kind 6 makes a throw through it terminate) or when every call it makes goes
# to a function that cannot, to an atomic builtin (__atomic_fetch_add_4 ...: a locked instruction or a libatomic call) or to one
# of the few libc routines that never throw. An indirect call, a call of a function the module does not define (operator new,
# __cxa_throw ...) can. Computed as the least set of the functions that can, from those with such a call, through their
# unguarded callers.
# (a name that never returns, such as an assertion failure, lets no exception out either: it ends the process)
NOTHROW_EXTERN = %w[memcpy memmove memset memcmp memchr strlen strcmp strncmp strchr strrchr strstr strcpy strncpy
                    malloc calloc realloc free snprintf vsnprintf printf fprintf puts fputs fwrite fflush getenv
                    pthread_mutex_lock pthread_mutex_unlock pthread_mutex_trylock pthread_self __errno_location
                    clock_gettime _setjmp setjmp _mm_pause
                    abort _exit __assert_fail __assert_perror_fail __stack_chk_fail _ZSt21__glibcxx_assert_failPKciS0_S0_ _ZSt9terminatev
                    _ZdlPv _ZdlPvm _ZdaPv _ZdaPvm _ZdlPvSt11align_val_t _ZdlPvmSt11align_val_t _ZdaPvSt11align_val_t
                    _ZdaPvmSt11align_val_t].freeze
# (scripts/pathb-nothrow.rb has the exception tables' copy of the list, without stdio's cancellation points: this file
# stays one file for the bc2cpp world)
# --nothrow-extern=NAME,NAME: more functions the module does not define that let no exception out (a project's own abort).
$nothrow_extra = []

def nothrow_extern?(name)
  return true if name.start_with?("__atomic_") || NOTHROW_EXTERN.include?(name) || $nothrow_extra.include?(name)
  # a destructor (D0Ev, D1Ev, D2Ev) is noexcept unless declared otherwise, which is rare: an exception out of one terminates
  name.start_with?("_Z") && (name.end_with?("D0Ev") || name.end_with?("D1Ev") || name.end_with?("D2Ev"))
end

def guarded_function?(f)
  frame = f.find { |c| head(c) == "slot" && head(c[2]) == "struct" && c[2][1].to_s.start_with?("\"__C") && c[3].to_i >= 200 }
  return false unless frame
  # the entry's kind byte is stored at offset 8: (let %r (ptr unsigned_char) (offset $"frame" 8)) (store unsigned_char %r (const unsigned_char 6))
  regs = {}
  f.each do |c|
    next unless head(c) == "let" && head(c[3]) == "offset" && c[3][1] == "$" + frame[1] && c[3][2].to_s == "8"
    regs[c[1]] = true
  end
  f.any? { |c| head(c) == "store" && regs[c[2]] && head(c[3]) == "const" && c[3][2].to_s == "6" }
end

def direct_callees(x, out, unknown)
  return unless x.is_a?(Array)
  if head(x) == "call"
    callee = x[2]
    if callee.is_a?(String) && callee.start_with?("&\"")
      out << unq(callee)
    else
      unknown[0] = true
    end
  end
  x.each { |y| direct_callees(y, out, unknown) }
end

def throwing_functions(forms)
  defs = {}
  forms.each { |f| defs[unq(f[1])] = f if head(f) == "function" }
  bad = {}
  callers = Hash.new { |h, k| h[k] = [] }
  work = []
  defs.each do |name, f|
    next if guarded_function?(f)
    callees = []
    unknown = [false]
    direct_callees(f, callees, unknown)
    risky = unknown[0]
    callees.uniq.each do |c|
      if defs.key?(c)
        callers[c] << name
      elsif !nothrow_extern?(c)
        risky = true
      end
    end
    if risky
      bad[name] = true
      work << name
    end
  end
  until work.empty?
    c = work.pop
    callers[c].each do |name|
      next if bad[name]
      bad[name] = true
      work << name
    end
  end
  bad
end

# The calls of x that can throw: those of functions in bad (throwing_functions), and any other not listed as safe.
def throwing_calls(x, bad)
  return 0 unless x.is_a?(Array)
  n = 0
  if head(x) == "call"
    callee = x[2]
    if !(callee.is_a?(String) && callee.start_with?("&\""))
      n = 1
    else
      name = unq(callee)
      safe = nothrow_extern?(name) || ($leaf_defs.key?(name) && !bad.key?(name))
      n = 1 unless safe
    end
  end
  x.each { |y| n += throwing_calls(y, bad) }
  n
end

# Whether e (the value of a let) is computed from the address of one of the frames or from a register already removed: an
# offset, bitcast or index of it, or a load through it.
def derived_of_removed?(e, fnames, removed_regs)
  base = case head(e)
         when "offset", "index" then e[1]
         when "bitcast", "load" then e[2]
         end
  base.is_a?(String) && (fnames.include?(base) || removed_regs.key?(base))
end

# The slots of a function that are EH frames (a struct "__C..." of 200 bytes or more)
def eh_frame_slots(f)
  f.select { |c| head(c) == "slot" && head(c[2]) == "struct" && c[2][1].to_s.start_with?("\"__C") && c[3].to_i >= 200 }
end

def leaf_eh_function(f, bad)
  frames = eh_frame_slots(f)
  return [f, 0] if frames.empty?   # (first: this reads the function's own slots, the calls are a walk of all of it)
  return [f, 0] if throwing_calls(f, bad) > 0
  fnames = frames.map { |c| "$" + c[1] }
  removed_regs = {}
  n = 0
  walk = lambda do |list|
    out = []
    list.each do |c|
      unless c.is_a?(Array)
        out << c
        next
      end
      h = head(c)
      drop = false
      if h == "slot" && fnames.include?("$" + c[1].to_s)
        drop = true
      elsif (h == "life-start" || h == "life-end") && fnames.include?(c[1])
        drop = true   # the lifetime facts of a frame (--scope-facts) go with it
      elsif h == "store" && c[2].is_a?(String) && EH_GLOBALS.include?(c[2])
        drop = true
      elsif h == "store" && (fnames.include?(c[2]) || removed_regs.key?(c[2]))
        drop = true
      elsif h == "let" && head(c[3]) == "load" && (EH_GLOBALS.include?(c[3][2]) || fnames.include?(c[3][2]))
        removed_regs[c[1]] = true
        drop = true
      elsif h == "let" && head(c[3]) == "offset" && fnames.include?(c[3][1])
        removed_regs[c[1]] = true
        drop = true
      elsif h == "let" && derived_of_removed?(c[3], fnames, removed_regs)
        # an address or a value read through the frame's address: the cleanup frame's fields (the region table, the objects'
        # addresses, the saved region number) are set up and read back through chains of offsets
        removed_regs[c[1]] = true
        drop = true
      end
      if drop
        n += 1
      else
        out << walk.call(c)
      end
    end
    out
  end
  g = walk.call(f)
  gone = fnames.to_a + removed_regs.keys
  return [f, 0] if atoms_of(g).any? { |a| gone.include?(a) }
  [g, n]
end

# Its (eh-noexcept) goes: QBE would give it a personality, an exception table and a handler that calls std::terminate.
def drop_unused_guards_pass(forms, report)
  n = 0
  forms = forms.map do |f|
    next f unless head(f) == "function" && f.any? { |c| head(c) == "eh-noexcept" }
    rest = f.reject { |c| head(c) == "eh-noexcept" }
    next f unless quiet_leaf?(rest.drop(2))
    n += 1
    rest
  end
  $stderr.write("pathb-ir-opt: dropped #{n} unused noexcept guard(s)\n") if report
  forms
end

def strip_leaf_eh_pass(forms, report)
  total = 0
  $leaf_defs = {}
  forms.each { |f| $leaf_defs[unq(f[1])] = true if head(f) == "function" }
  # Only a function with an EH frame can lose one, and only then are the throwing functions needed: a C module has none.
  if forms.any? { |f| head(f) == "function" && !eh_frame_slots(f).empty? }
    bad = throwing_functions(forms)
    forms = forms.map do |f|
      next f unless head(f) == "function"
      g, n = leaf_eh_function(f, bad)
      total += n
      g
    end
  end
  $stderr.write("pathb-ir-opt: dropped #{total} EH frame statement(s) of functions that cannot throw\n") if report
  forms
end

# ---- the size of EH frames (--shrink-eh-frames) --------------------------------------------------------------------------------
# Every EH stack entry is a slot of the front end's 240-byte struct, whatever its kind (a try block's entry holds a 200-byte jmp_buf
# at its variant). A function's entry (kind 1: next, kind, the region table, the object table, the array table and the saved region
# number) ends at byte 42, and a noexcept function's (kind 6) at byte 9, and the runtime reads only the fields the compiled code
# wrote. So a frame whose every use is a store or a load at a constant offset (through offset and bitcast of its address), or the
# push of its address on the EH stack top, needs only the bytes it accesses, rounded up to 8: its slot size is cut to that. A try
# block's entry passes the address of its jmp_buf to _setjmp, which the pass does not follow: it stays whole.
EH_CONTAINERS = %w[block then else body step loop if switch].freeze

def digits?(s)
  s.is_a?(String) && !s.empty? && s.chars.all? { |c| c >= "0" && c <= "9" }
end

# The byte extent of the accesses to the frame slot whose atom is `atom` in the function form f, or nil when some use is not one
# of those above.
def eh_frame_extent(f, atom)
  regs = {}   # register => byte offset from the frame's address (offset and bitcast chains)
  extent = 16
  ok = true
  mentioned = lambda do |x|
    atoms_flat(x).any? { |a| a == atom || regs.key?(a) }
  end
  walk = lambda do |x|
    next unless ok && x.is_a?(Array)
    h = head(x)
    if EH_CONTAINERS.include?(h)
      x.each { |y| walk.call(y) }
      next
    end
    base = nil
    k = nil
    if h == "let" && x.length == 4 && x[3].is_a?(Array)
      rv = x[3]
      if head(rv) == "offset" && rv.length == 3
        base = rv[1]
        k = rv[2]
      elsif head(rv) == "bitcast" && rv.length == 3
        base = rv[2]
        k = "0"
      end
    end
    if base && (base == atom || regs.key?(base))
      if digits?(k)
        regs[x[1]] = (base == atom ? 0 : regs[base]) + k.to_i
      else
        ok = false
      end
    elsif h == "let" && x.length == 4 && head(x[3]) == "load" && x[3].length == 3 && (x[3][2] == atom || regs.key?(x[3][2]))
      size = scalar_size_of(x[3][1])
      if size
        extent = [extent, (x[3][2] == atom ? 0 : regs[x[3][2]]) + size].max
      else
        ok = false
      end
    elsif (h == "life-start" || h == "life-end") && x[1] == atom
      nil   # a lifetime fact (--scope-facts) names the frame without using it
    elsif h == "store" && x.length == 4 && x[2] == "@\"__curr_eh_stack_entry\"" && x[3] == atom
      nil   # the push of the entry on the EH stack
    elsif h == "store" && x.length == 4 && (x[2] == atom || regs.key?(x[2]))
      size = scalar_size_of(x[1])
      if size && !mentioned.call(x[3])
        extent = [extent, (x[2] == atom ? 0 : regs[x[2]]) + size].max
      else
        ok = false
      end
    elsif mentioned.call(x)
      ok = false
    end
  end
  f.each { |c| walk.call(c) unless head(c) == "slot" }
  ok ? extent : nil
end

def shrink_eh_frames_pass(forms, report)
  saved = 0
  forms = forms.map do |f|
    next f unless head(f) == "function"
    changed = false
    children = f.map do |c|
      if head(c) == "slot" && c.length >= 5 && head(c[2]) == "struct" && c[2][1].to_s.start_with?("\"__C") && c[3].to_i >= 200
        e = eh_frame_extent(f, "$" + c[1])
        size = e && (e + 7) / 8 * 8
        if size && size < c[3].to_i
          saved += c[3].to_i - size
          changed = true
          c[0, 3] + [size.to_s] + c[4..-1]
        else
          c
        end
      else
        c
      end
    end
    changed ? children : f
  end
  $stderr.write("pathb-ir-opt: cut #{saved} byte(s) off the EH frames\n") if report
  forms
end

# ---- unreachable functions (--prune-unreachable=SUBSTR) -------------------------------------------------------------------
# Drops the functions and the global or data objects that no root reaches. The roots are the functions whose name contains
# SUBSTR (the SYCL device build's entry kernels, __nfcxx_sycl_entry_). A reached function or object reaches each function or
# object whose name it holds (a &"f", $"x" or @"g" atom), called or not. The IR names every global and function, so a form that
# no reached code names cannot be used by the device; the emitters take only what their kernels reach.
SYCL_ENTRY = "__nfcxx_sycl_entry_"

# --prune-unused: the roots are the definitions that another object can see (neither (static) nor (weak): a weak function or
# object, a template or inline one, is emitted only where it is used), the (constructor) and (destructor) functions and the
# thread-locals; the rest of the module is kept only when a root reaches it by name. A host TU of libstdc++ and vulkan.hpp
# carries tens of thousands of unused instances (ggml-vulkan.cpp: 42720 functions and 129 MB of IR, 8248 and 48 MB after this),
# which --inline would spend its time on.
UNUSED_ROOTS = "\0unused"

def external_root?(f)
  return false if head(f) == "data"
  # the other units to refer to it (the object it names is kept by the same rule as its functions).
  attrs = f.drop(2).select { |c| c.is_a?(Array) && c[0].is_a?(String) }.map { |c| c[0] }
  return true if attrs.include?("constructor") || attrs.include?("destructor") || attrs.include?("thread") || attrs.include?("used")
  # (weak attr), __attribute__((weak)) on a definition, is an interface symbol that another object may override or use: a root, unlike
  # the plain (weak) of an inline or template copy.
  return true if f.drop(2).any? { |c| c.is_a?(Array) && c[0] == "weak" && c.length == 2 }
  return false if attrs.include?("weak") || attrs.include?("static")
  true   # a definition (or declaration) of external linkage
end

# A vtable (_ZTV...) is a root when its class has a function of external linkage defined in this unit: the class's key
# function, or another member. EDG marks such a vtable COMDAT even in the key function's unit, where gcc emits it strong for
# the other units; a vtable of a class defined elsewhere is not kept. A local class (_ZTVZ...) is used only in its own unit.
def vtable_roots(nodes)
  defined = nodes.keys.select { |n| head(nodes[n]) == "function" && external_root?(nodes[n]) }
  nodes.keys.select do |n|
    next false unless n.start_with?("_ZTV") && !n.start_with?("_ZTVZ")
    body = n[4..]
    inner = body.start_with?("N") && body.end_with?("E") ? body[1..-2] : body
    pres = ["_ZN#{inner}", "_ZNK#{inner}"]
    defined.any? { |fn| pres.any? { |pre| fn.start_with?(pre) } }
  end
end

# The quoted names in x: the "...", $"...", &"..." and @"..." atoms (a local slot, a function, a global), in order.
def quoted_names(x, out)
  if x.is_a?(Array)
    x.each { |y| quoted_names(y, out) }
  elsif x.is_a?(String) && (x[0] == "\"" || (x.length > 1 && (x[0] == "$" || x[0] == "&" || x[0] == "@") && x[1] == "\""))
    out << unq(x[0] == "@" ? x[1..-1] : x)
  end
  out
end

# The names each node of prune_pass names (quoted_names of its body), by node name, or nil: prune_pass then collects them as
# it reaches each node. scripts/pathb-ir-opt-par.rb collects them for every node on forked workers (prune_node_names).
def prune_names(_nodes, _entries); end

# The names in quoted_names(body) that are keys of nodes or entries, each once (what prune_pass reaches through). memo: a
# quoted name by its atom (nil for an atom that is not one), kept across calls.
def prune_node_names(body, nodes, entries, memo, out = {})
  body.each do |x|
    if x.is_a?(Array)
      prune_node_names(x, nodes, entries, memo, out)
    elsif x.is_a?(String)
      c = memo.fetch(x) { memo[x] = quoted_names(x, [])[0] }
      out[c] = true if c && (nodes.key?(c) || entries.key?(c))
    end
  end
  out
end

# The functions and objects (global, data) that the functions whose names contain substr reach. An object is reached only
# when a reached function or object names it: the other top-level forms of a module (static tables of host code, for one)
# are not roots, so the functions that only they name are dropped too. A name shared by two forms keeps both (a conservative
# match on the name, never a miss).
$prune_quoted = IdentityMap.new
def prune_pass(forms, substr, report)
  nodes = {}
  forms.each { |f| nodes[unq(f[1])] = f if %w[function global data].include?(head(f)) }
  # The x87 thunks are not nodes, but they name the functions they reach: an entry thunk (x87-thunk entry|entryc "F" ...)
  # is the C-convention symbol F of the long double function __nfcxx_ldr_F, and a call thunk (call|callc "F", callv|callvc
  # "F") is the symbol of a call of F (scripts/pathb-x87-thunks.rb). Once a call is inlined, nothing else names F or
  # __nfcxx_ldr_F, so the thunk's name keeps them: entries maps a thunk symbol to the nodes it reaches.
  entries = {}
  forms.each do |f|
    next unless head(f) == "x87-thunk"
    k = f[1].to_s
    if %w[entry entryc].include?(k)
      entries[unq(f[2])] = ["__nfcxx_ldr_" + unq(f[2])]
    elsif %w[call callc].include?(k)
      entries["__nfcxx_x87c_" + unq(f[2])] = [unq(f[2])]
    elsif %w[callv callvc].include?(k)
      tail = f[3].is_a?(String) && f[3].start_with?("\"") ? "_A" + unq(f[3]) + "R" + f[4].to_s : "_I#{f[3]}S#{f[4]}V#{f[5]}"
      entries["__nfcxx_x87cv_" + unq(f[2]) + tail] = [unq(f[2])]
    end
  end
  if substr.is_a?(Array)
    # --kernel-roots: a CUDA device unit's kernels, named as the source names them (cuda-rewrite --kernels): the IR name, or
    # a C++ function's mangled _Z<len><name>..., the rule pathb-ptx-emit uses. A kernel that matches no function keeps
    # everything (no pruning): a name this rule misses costs time, never a function.
    fnames = nodes.keys.select { |n| head(nodes[n]) == "function" }
    roots = []
    missing = false
    substr.each do |k|
      hit = fnames.select { |n| n == k || n.start_with?("_Z#{k.size}#{k}") }
      missing = true if hit.empty?
      roots.concat(hit)
    end
    return forms if missing
    $kernel_functions = {}
    roots.each { |n| $kernel_functions[n] = true }
  end
  queue = if substr.is_a?(Array)
            # and every global and data object (the image registers them for the host's symbol calls)
            roots + nodes.keys.reject { |n| head(nodes[n]) == "function" }
          elsif substr == UNUSED_ROOTS
            # An alias (the kernel's SYSCALL_DEFINE0: `long __x64_sys_getpid(...) __alias(__do_sys_getpid)`, the target a static
            # function) is emitted, so its target is a root: (alias NAME TARGET KIND).
            targets = forms.select { |f| head(f) == "alias" && f[2].is_a?(String) }.map { |f| unq(f[2]) }
            nodes.keys.select { |n| external_root?(nodes[n]) || targets.include?(n) } + vtable_roots(nodes)
          else
            nodes.keys.select { |n| head(nodes[n]) == "function" && n.include?(substr) }
          end
  # An alias form (the GNU alias attribute, (alias NAME TARGET KIND [weak])) is kept whatever the pruning (pathb-ssa-build's
  # alias markers), so its target is reached: a static function that only an alias names is still defined for it.
  forms.each { |f| queue << unq(f[2]) if head(f) == "alias" && f[2] }
  seen = {}
  named = prune_names(nodes, entries)
  until queue.empty?
    n = queue.pop
    next if seen[n]
    seen[n] = true
    if nodes.key?(n)
      # (the names of a node are kept while the node is the same object: a module is pruned up to three times, and the
      # later passes leave most of its functions as they were)
      node = nodes[n]
      names = named ? named[n] : $prune_quoted.fetch(node) { $prune_quoted[node] = quoted_names(node.drop(2), []).uniq }
      names.each { |c| queue << c if (nodes.key?(c) || entries.key?(c)) && !seen[c] }
    end
    (entries[n] || []).each { |t| queue << t unless seen[t] }
  end
  out = forms.select { |f| !%w[function global data].include?(head(f)) || seen[unq(f[1])] }
  $stderr.write("pathb-ir-opt: kept #{seen.size} of #{nodes.size} functions and objects (reachable from #{substr.is_a?(Array) ? "#{substr.size} kernels" : substr})\n") if report
  out
end

# The workers of --sroa: the serial pass (see sroa_pass), so one.
# ---- pure calls in loops (--hoist-pure) ---------------------------------------------------------------------------------
# A call of a function of the module that has no side effects, with arguments that do not change during a loop, is computed
# at most once per entry to the loop: the first execution the program makes stores the result and sets a flag (both slots
# of the caller, the flag reset before the loop), and the later executions read the result. Rule: no call is speculated.
# The memoised call runs exactly where the original program first runs it, so a loop that never reaches it never calls the
# function, and a call under a condition runs the first time the condition holds. The result equals the original's because
# the callee is deterministic, its arguments are the same, and nothing in the loop changes the memory it reads.
#
# A function is pure when it writes no memory outside its own frame and has no opaque operation (asm, a volatile or
# fence access, a call of an extern or indirect function) and cannot let an exception out (throwing_functions). Its reads
# are not restricted: the loop decides whether they can change (hp_conflict?).
#
# Memory is named by roots, per pointer value: "P<i>" the pointee of parameter i, "G:<name>" a global object, "L:<name>" a
# slot of the function, "U" unknown memory. A root of a pointer value is found flow-insensitively (hp_state): a parameter
# is P<i>, a global or slot address is G or L, a pointer loaded from a slot is what was stored in it, and anything else
# (a pointer loaded through memory, a call result, an int converted to a pointer) is U. A slot whose address is passed
# to a call, returned or stored, or written through a derived address, holds U. A loop writes the roots of its stores and
# of the writes of its callees (mapped through their arguments); a parameter's pointee is external memory, so in a loop
# it is U. The loop keeps a pure call only when its arguments are invariant (constants, addresses, or registers defined
# outside the loop) and no root it writes is a root it reads (hp_conflict?). A loop with an opaque operation, a label or
# an extern call is left alone.
HP_U = "U"
HP_SIZES = { "bool" => 1, "char" => 1, "unsigned_char" => 1, "short" => 2, "unsigned_short" => 2, "int" => 4,
             "unsigned_int" => 4, "long" => 8, "unsigned_long" => 8, "long_long" => 8, "unsigned_long_long" => 8,
             "float" => 4, "double" => 8 }.freeze
HP_OPAQUE_HEADS = %w[asm-block asm-decl fence load.v store.v label].freeze

def hp_ptr?(t)
  while t.is_a?(Array) && (head(t) == "const" || head(t) == "volatile") && t.length == 2
    t = t[1]
  end
  head(t) == "ptr"
end

def hp_norm(roots)
  roots.map { |r| r.start_with?("P") ? HP_U : r }.uniq
end

def hp_local(roots)
  roots.select { |r| r.start_with?("L:") }
end

# The roots of a value used as a pointer (a base of offset, index or bitcast).
def hp_base_roots(x, st)
  if x.is_a?(String)
    return st[:regs].fetch(x) { [HP_U] } if x.start_with?("%") && (hp_ptr?(st[:types][x]) || st[:types][x].nil?)
    return [HP_U] if x.start_with?("%")
    return hp_roots(x, st) if x.start_with?("$") || x.start_with?("@")
    return []
  end
  return [] unless x.is_a?(Array)
  case head(x)
  when "const", "null" then []
  when "load", "offset", "index", "bitcast" then hp_roots(x, st)
  else [HP_U]
  end
end

def hp_roots(x, st)
  if x.is_a?(String)
    if x.start_with?("%")
      return [HP_U] if st[:setregs].key?(x)
      return st[:regs].fetch(x) { [HP_U] }
    end
    return ["L:" + unq(x)] if x.start_with?("$\"")
    return ["G:" + unq(x)] if x.start_with?("@\"")
    return []
  end
  return [] unless x.is_a?(Array)
  case head(x)
  when "const", "null" then []
  when "load"
    return [] unless hp_ptr?(x[1])
    a = x[2]
    if a.is_a?(String) && a.start_with?("$\"")
      st[:slots].fetch(unq(a)) { [] }
    else
      [HP_U]
    end
  when "offset", "index" then hp_base_roots(x[1], st)
  when "bitcast" then hp_ptr?(x[1]) ? hp_base_roots(x[2], st) : []
  else hp_ptr?(x[1]) ? [HP_U] : []
  end
end

# The call arguments of a call form (x[3..]).
def hp_args(c)
  c[3..-1] || []
end

# The roots of each module function's pointer slots and registers, and the slots whose address leaves the function.
def hp_state(f)
  st = { regs: {}, types: {}, slots: {}, setregs: {} }
  f.each do |c|
    next unless head(c) == "params"
    c.drop(1).each_with_index do |p, i|
      st[:regs][p[1]] = ["P#{i}"]
      st[:types][p[1]] = p[3]
    end
  end
  forms = all_forms(f)
  # the forms each round reads, in the order of the function: its lets, and the statements through which an address leaves
  # (a round over every form of a function that inlined many callees, 24 rounds over 147,000 forms, was most of this pass)
  lets = []
  effects = []
  steps = []
  forms.each do |x|
    case head(x)
    when "set"
      st[:setregs][x[1]] = true
      effects << x
      steps << x
    when "let"
      lets << x
      steps << x
    when "call", "return", "store"
      effects << x
      steps << x
    end
  end
  # The first round is two sweeps, every let and then every effect, so that an effect reads the roots of each register. The
  # later rounds take the lets and effects together in the function's order: a slot that a store widens reaches the loads
  # after it in the same round, and a long function settles in a few rounds instead of one per link of its longest chain
  # of stores and loads (24 rounds on a function of 147,000 forms).
  first = true
  loop do
    changed = false
    (first ? lets + effects : steps).each do |x|
      case head(x)
      when "let"
        st[:types][x[1]] = x[2]
        r = st[:setregs].key?(x[1]) ? [HP_U] : hp_roots(x[3], st)
        if st[:regs][x[1]] != r
          st[:regs][x[1]] = r
          changed = true
        end
      when "call"
        hp_args(x).each { |a| changed = true if hp_escape(hp_roots(a, st), st) }
      when "return"
        changed = true if x.length > 1 && hp_escape(hp_roots(x[1], st), st)
      when "set"
        changed = true if hp_escape(hp_roots(x[2], st), st)
      when "store"
        r = hp_roots(x[3], st)
        changed = true if hp_escape(r, st)
        a = x[2]
        if a.is_a?(String) && a.start_with?("$\"")
          s = unq(a)
          add = if hp_ptr?(x[1]) then r
                elsif HP_SIZES.key?(x[1]) then []
                else [HP_U]
                end
          changed = true if hp_add_slot(st, s, add)
        else
          # a store through a derived address may write a pointer into the slots it reaches
          hp_local(hp_roots(a, st)).each { |l| changed = true if hp_add_slot(st, l[2..-1], [HP_U]) }
        end
      end
    end
    first = false
    break unless changed
  end
  st
end

def hp_add_slot(st, s, roots)
  old = st[:slots].fetch(s) { [] }
  new_roots = old | roots
  return false if new_roots.length == old.length
  st[:slots][s] = new_roots
  true
end

# Records the locals whose address is in roots as escaped (their contents may change through any call, return or store):
# a slot whose address escapes holds U. Returns whether something new was recorded.
def hp_escape(roots, st)
  changed = false
  hp_local(roots).each do |l|
    changed = true if hp_add_slot(st, l[2..-1], [HP_U])
  end
  changed
end

# The summary of a function (its writes and reads of non-local memory, in its own parameters' terms, and whether it has an
# opaque operation). Callee summaries come from summ; calls to functions of the module map their roots through the arguments.
def hp_map(roots, args, st)
  out = []
  roots.each do |q|
    if q.start_with?("P")
      i = q[1..-1].to_i
      out.concat(i < args.length ? hp_base_roots(args[i], st) : [HP_U])
    else
      out << q
    end
  end
  out.uniq
end

def hp_same?(a, b)
  a[:opaque] == b[:opaque] && a[:w].sort == b[:w].sort && a[:r].sort == b[:r].sort
end

# One walk of a function for its summary: nil when it has an opaque operation of its own or calls outside the module, else
# its stores, loads and calls of module functions, in the function's order: [:w, ADDRESS], [:r, ADDRESS], [:call, NAME, ARGS].
def hp_items(f, defs)
  items = []
  all_forms(f).each do |x|
    h = head(x)
    if HP_OPAQUE_HEADS.include?(h)
      return nil
    elsif h == "store"
      items << [:w, x[2]]
    elsif h == "load"
      items << [:r, x[2]]
    elsif h == "call"
      callee = x[2]
      return nil unless callee.is_a?(String) && callee.start_with?("&\"") && defs.key?(unq(callee))
      items << [:call, unq(callee), hp_args(x)]
    end
  end
  items
end

# The state of function g (hp_state), computed when first asked for: an opaque function without a loop never needs one.
def hp_state_of(states, defs, g)
  states[g] = hp_state(defs[g]) unless states.key?(g)
  states[g]
end

# The summaries of the module's functions: the least fixed point over the calls.
# What a summary's readers use is its opaque flag and, only when that is false, its writes and reads (hp_loop_info,
# hp_memo_candidate?). So a function that is opaque by itself (most are: a call outside the module is enough) has its summary
# at once, with no state and no roots, and takes no part in the rounds. For the others, the roots of their own stores and
# loads do not depend on the summaries and are computed once, and a round computes a function again only when a callee's
# summary changed since its last computation, which gives what computing it again would.
def hp_summaries(defs, states)
  summ = {}
  items = {}
  callees = {}
  open = []
  defs.each do |g, f|
    its = hp_items(f, defs)
    if its.nil?
      summ[g] = { w: [], r: [], opaque: true }
      next
    end
    st = hp_state_of(states, defs, g)
    items[g] = its.map { |i| i[0] == :call ? i : [i[0], hp_roots(i[1], st)] }
    callees[g] = its.select { |i| i[0] == :call }.map { |i| i[1] }.uniq
    summ[g] = { w: [], r: [], opaque: false }
    open << g
  end
  tick = 0
  changed_at = {}
  computed_at = {}
  loop do
    changed = false
    open.each do |g|
      next if summ[g][:opaque]
      at = computed_at[g]
      next if at && callees[g].none? { |c| (changed_at[c] || 0) > at }
      st = states[g]
      w = {}
      r = {}
      opaque = false
      items[g].each do |i|
        if i[0] == :w
          i[1].each { |q| w[q] = true }
        elsif i[0] == :r
          i[1].each { |q| r[q] = true }
        else
          s = summ[i[1]]
          if s[:opaque]
            opaque = true
            break
          end
          hp_map(s[:w], i[2], st).each { |q| w[q] = true }
          hp_map(s[:r], i[2], st).each { |q| r[q] = true }
        end
      end
      computed_at[g] = tick
      s = if opaque then { w: [], r: [], opaque: true }
          else { w: w.keys.reject { |q| q.start_with?("L:") }, r: r.keys.reject { |q| q.start_with?("L:") }, opaque: false }
          end
      unless hp_same?(s, summ[g])
        summ[g] = s
        tick += 1
        changed_at[g] = tick
        changed = true
      end
    end
    break unless changed
  end
  summ
end

# Whether a loop's writes (w) can change what a call reads (r): unknown memory on either side, or a root on both.
def hp_conflict?(w, r)
  return false if w.empty?
  w.include?(HP_U) || r.include?(HP_U) || !(w & r).empty?
end

# The loop's writes (normalised to the caller's roots), its defined registers, and whether it has an opaque operation.
def hp_loop_info(loop, st, defs, summ)
  w = {}
  dset = {}
  opaque = false
  all_forms(loop).each do |x|
    h = head(x)
    if h == "let" || h == "set"
      dset[x[1]] = true
    end
    if HP_OPAQUE_HEADS.include?(h)
      opaque = true
    elsif h == "store"
      hp_roots(x[2], st).each { |q| w[q] = true }
    elsif h == "call"
      callee = x[2]
      if callee.is_a?(String) && callee.start_with?("&\"") && defs.key?(unq(callee))
        s = summ[unq(callee)]
        if s[:opaque]
          opaque = true
        else
          hp_map(s[:w], hp_args(x), st).each { |q| w[q] = true }
        end
      else
        opaque = true
      end
    end
  end
  { w: hp_norm(w.keys), defs: dset, opaque: opaque, flags: [] }
end

def hp_invariant?(a, defs)
  if a.is_a?(String)
    a.start_with?("%") ? !defs.key?(a) : true
  else
    head(a) == "const" || head(a) == "null"
  end
end

# The statement (let %n T (call T &"g" ARGS)) may become the memoised form: g is pure, its arguments are invariant in the loop
# and the loop cannot change what g reads.
def hp_memo_candidate?(s, info, st, defs, summ, pure)
  return false unless head(s) == "let" && head(s[3]) == "call" && !info[:opaque]
  c = s[3]
  callee = c[2]
  return false unless callee.is_a?(String) && callee.start_with?("&\"")
  g = unq(callee)
  return false unless pure[g]
  t = s[2]
  return false unless (t.is_a?(String) && HP_SIZES.key?(t)) || hp_ptr?(t)
  args = hp_args(c)
  return false unless args.all? { |a| hp_invariant?(a, info[:defs]) }
  r = hp_norm(hp_map(summ[g][:r], args, st))
  !hp_conflict?(info[:w], r)
end

# Rewrites the statements of list x. ctx is the innermost loop (nil outside loops), env the pass state.
def hp_rewrite(x, ctx, env)
  return x unless x.is_a?(Array)
  out = []
  x.each do |y|
    if y.is_a?(Array) && head(y) == "loop"
      info = hp_loop_info(y, env[:st], env[:defs], env[:summ])
      ny = [y[0]] + y.drop(1).map { |c| c.is_a?(Array) ? hp_rewrite(c, info, env) : c }
      info[:flags].each { |d| out << ["store", "bool", "$\"#{d}\"", ["const", "bool", "0"]] }
      out << ny
    elsif ctx && y.is_a?(Array) && hp_memo_candidate?(y, ctx, env[:st], env[:defs], env[:summ], env[:pure])
      out.concat(hp_memo_stmts(y, ctx, env))
    else
      out << hp_rewrite(y, ctx, env)
    end
  end
  out
end

def hp_fresh(env)
  id = "%#{env[:next_id]}"
  env[:next_id] += 1
  id
end

# (let %n T (call ...)) becomes: if the flag is clear, call and store the result and set the flag; then %n reads the result.
def hp_memo_stmts(s, ctx, env)
  t = s[2]
  size = t.is_a?(String) ? HP_SIZES[t] : 8
  env[:counter] += 1
  d = "pc.d.#{env[:counter]}"
  v = "pc.v.#{env[:counter]}"
  env[:slots] << ["slot", "\"#{d}\"", "bool", "1", "1"]
  env[:slots] << ["slot", "\"#{v}\"", t, size.to_s, size.to_s]
  ctx[:flags] << d
  flag = hp_fresh(env)
  res = hp_fresh(env)
  [["block",
    ["let", flag, "bool", ["load", "bool", "$\"#{d}\""]],
    ["if", flag, ["then"], ["else", ["block", ["let", res, t, s[3]], ["store", t, "$\"#{v}\"", res],
                                     ["store", "bool", "$\"#{d}\"", ["const", "bool", "1"]]]]]],
   ["let", s[1], t, ["load", t, "$\"#{v}\""]]]
end

# Whether x has a direct call of a function that pure names (hoist_pure_pass)
def hp_calls_pure?(x, pure)
  if x[0] == "call"
    c = x[2]
    return true if c.is_a?(String) && c.start_with?("&\"") && pure[unq(c)]
  end
  x.each { |y| return true if y.is_a?(Array) && hp_calls_pure?(y, pure) }
  false
end

def hoist_pure_pass(forms, report)
  defs = {}
  forms.each { |f| defs[unq(f[1])] = f if head(f) == "function" }
  states = {}   # filled when a function's state is first needed (hp_state_of)
  summ = hp_summaries(defs, states)
  # A call is memoised only when its callee is pure, so a module without a pure function, and a function that calls none,
  # are left as they are without the walks below (the throwing functions, a state, a rewrite of every loop function).
  pure = {}
  summ.each { |g, s| pure[g] = true if !s[:opaque] && s[:w].empty? }
  unless pure.empty?
    bad = throwing_functions(forms)
    pure.delete_if { |g, _| bad.key?(g) }
  end
  total = 0
  unless pure.empty?
    forms = forms.map do |f|
      next f unless head(f) == "function" && count_heads(f, "loop") > 0 && hp_calls_pure?(f, pure)
      env = { st: hp_state_of(states, defs, unq(f[1])), defs: defs, summ: summ, pure: pure, counter: 0, slots: [],
              next_id: max_id(f) + 1 }
      children = hp_rewrite(f.drop(2), nil, env)
      next f if env[:counter] == 0
      total += env[:counter]
      ["function", f[1]] + insert_slots(children, env[:slots])
    end
  end
  $stderr.write("pathb-ir-opt: memoised #{total} pure call(s) in loops\n") if report
  forms
end

def default_jobs
  1
end

# ---- loop unswitching (--unswitch) --------------------------------------------------------------------------------------
# A loop whose body tests a local scalar that the loop never writes, (if %r ...) with (let %r T (load T $S)) in the loop,
# becomes two copies of the loop under one test made before it:
#   (block (let %c T (load T $S)) (if %c (then LOOP') (else LOOP'')))
# LOOP' is the loop with each such if replaced by its then statements, LOOP'' by its else statements (a block: break and
# continue inside keep their loop). The ifs on S in a loop body split it into blocks the GPU back end schedules apart
# (llama.cpp's mul_mat_vec_q with the fused gate: `if (use_gate)` between the row's dot products keeps ptxas from issuing
# the gate's loads with the others, so the loop waits for memory four times instead of once, as nvcc's unswitched loop does).
# Rule: S is a slot only ever loaded and stored by name (its address is not taken, so no call or pointer writes it), the
# loop (nested loops included) has no store to S, and %r is not changed by a set. The test reads S before the loop, where
# S has the value every read in the loop sees. The labels of the loop's second copy get fresh names (subst's label suffix),
# so a loop with labels and gotos is unswitched when its gotos jump to its own labels and no goto outside jumps into it
# (a switch's `break` inside the loop is one: llama.cpp's mul_mat_vec_q sums its rows in a loop that ends with
# `if (use_gate) switch (glu_op) ...`, and the ifs on use_gate kept each row's reduction and store apart, so the block's last
# warp did the four rows one after the other while the block held its registers). A loop with an asm block is left alone,
# and so is one over UNSWITCH_MAX_NODES nodes or past the function's growth cap. The innermost loop is unswitched
# first; the test made for it does not unswitch an enclosing loop again. GPU device modules only (--device-module).
# A loop with an operation between threads (a shuffle, a vote, a barrier) is unswitched only when S has the same value in every
# thread of the block (us_uniform): else a warp's threads would run it in different copies of the loop, which CUDA leaves
# undefined for the .sync operations, and ptxas makes each of them wait for the others (InstantGS's fusedssimCUDA tests
# "this thread's column is in the image": twice the time).
UNSWITCH_MAX_NODES = 40_000
US_CROSS_THREAD = /sync|shfl|bar|vote|ballot|match|activemask|lanemask|reduce/
# the calls that give each thread of a block the same value
US_UNIFORM_CALLS = /\A&"__nfcxx_(ctaid|ntid|nctaid)(_[xyz])?"\z/
$kernel_functions = {}   # the kernels' IR names (--kernel-roots): their parameters are the same for every thread
$unswitch_max_growth = 2.0   # a function grows by unswitching to at most this times its size

def unswitch_pass(forms, report)
  done = 0
  out = forms.map do |f|
    f = parse(tokenize(f))[0] if f.is_a?(String)
    next f unless head(f) == "function"
    n, g = unswitch_function(f)
    done += n
    g
  end
  $stderr.write("pathb-ir-opt: unswitched #{done} loop(s)\n") if report
  out
end

def us_slot?(a)
  a.is_a?(String) && a.start_with?("$\"")
end

# The slots of fn that are only the operand of (load T $S) and the target of (store T $S V) (a Hash used as a set).
def us_named_only_slots(fn)
  all = Hash.new(0)
  named = Hash.new(0)
  walk = lambda do |x|
    return unless x.is_a?(Array)
    h = x[0]
    named[x[2]] += 1 if (h == "load" || h == "store") && x.length >= 3 && us_slot?(x[2])
    x.each { |y| y.is_a?(Array) ? walk.(y) : (all[y] += 1 if us_slot?(y)) }
  end
  fn.each { |x| walk.(x) if x.is_a?(Array) && x[0] != "slot" }
  simple = {}
  all.each { |s, n| simple[s] = true if n == named[s] }
  simple
end

def us_new_acc
  { stores: {}, sets: {}, lets: {}, opaque: false, labels: {}, gotos: Hash.new(0) }
end

def us_scan(x, acc)
  return unless x.is_a?(Array)
  case x[0]
  when "store" then acc[:stores][x[2]] = true if us_slot?(x[2])
  when "set" then acc[:sets][x[1]] = true
  when "let" then acc[:lets][x[1]] = x[3]
  when "label" then x[1].is_a?(String) ? acc[:labels][x[1]] = true : acc[:opaque] = true
  when "goto" then x[1].is_a?(String) ? acc[:gotos][x[1]] += 1 : acc[:opaque] = true
  when "asm-block" then acc[:opaque] = true
  end
  x.each { |y| us_scan(y, acc) }
end

# The (if %r ...) of loop on a slot it may unswitch: [slot, type, the condition registers on it (a Hash)], or nil.
def us_candidate(loop, simple, made, fn_gotos)
  acc = us_new_acc
  us_scan(loop, acc)
  return nil if acc[:opaque]
  # its gotos stay inside it, and nothing outside jumps to its labels
  return nil unless acc[:gotos].all? { |l, n| acc[:labels].key?(l) && fn_gotos[l] == n }
  return nil unless acc[:labels].keys.all? { |l| fn_gotos[l] == acc[:gotos][l] }
  first = nil
  type = nil
  find = lambda do |x, top|
    return unless x.is_a?(Array) && first.nil?
    if x[0] == "if" && top && x[1].is_a?(String) && !made.key?(x[1]) && !acc[:sets].key?(x[1])
      v = acc[:lets][x[1]]
      if v.is_a?(Array) && v[0] == "load" && v.length == 3 && us_slot?(v[2]) && simple.key?(v[2]) &&
         !acc[:stores].key?(v[2])
        first = v[2]
        type = v[1]
      end
    end
    # an if inside a nested loop is that loop's (unswitched first, innermost)
    x.each { |y| find.(y, top && !(y.is_a?(Array) && y[0] == "loop")) }
  end
  loop[1..-1].each { |y| find.(y, true) }
  return nil if first.nil?
  # every if of the loop on a register that loads the slot is resolved in the copies, nested loops' too
  regs = {}
  acc[:lets].each do |r, v|
    regs[r] = true if v.is_a?(Array) && v[0] == "load" && v.length == 3 && v[2] == first && !acc[:sets].key?(r)
  end
  [first, type, regs]
end

# x with each (if %r (then A...) (else B...)) on a register of regs replaced by (block A...) (side "then") or (block B...)
def us_resolve(x, regs, side)
  return x unless x.is_a?(Array)
  if x[0] == "if" && regs.key?(x[1])
    arm = x[2..-1].find { |y| y.is_a?(Array) && y[0] == side }
    return ["block"] + (arm ? arm[1..-1].map { |y| us_resolve(y, regs, side) } : [])
  end
  x.map { |y| us_resolve(y, regs, side) }
end

# Whether x has an operation between threads: such a call or inline asm, or a call of a function that may have one.
def us_cross_thread?(x)
  return false unless x.is_a?(Array)
  case x[0]
  when "call"
    n = x[2]
    return true unless n.is_a?(String) && n.start_with?("&\"__nfcxx_") && !n.start_with?("&\"__nfcxx_k_")
    return true if n.match?(US_CROSS_THREAD)
  when "ptx-asm", "asm", "asm-block"
    return true if x[1].is_a?(String) && x[1].match?(US_CROSS_THREAD)
  end
  x.any? { |y| us_cross_thread?(y) }
end

# The registers and slots of fn that may differ between the threads of a block (a Hash used as a set). A value is the same for
# all when it is made of constants, a kernel's parameters (a struct's fields too, when it only reads them) and the block's ids and sizes, and, where a register or a slot has
# several values, when every test that chooses among them is and no goto passes over one of them. Every other load, call and asm result counts as different.
#
# The answer is for a place in outer, the outermost loop around it (or nil). A thread that breaks out of that loop is not at
# the place any more, and one that returns is nowhere, so neither chooses a value there; one that breaks out of an inner loop
# comes back to it in the outer loop's next round.
def us_varying(fn, simple, outer)
  varying = {}
  writes = Hash.new { |h, k| h[k] = [] }   # register or slot => [the value, the registers tested around it]
  gotos = []    # [label, its place in the text], and the labels' places: a jump may pass over the writes between the two
  labels = {}
  place = 0
  kernel = $kernel_functions.key?(unq(fn[1]))
  # the addresses in a kernel's struct parameters: what they hold is the same for every thread, as the other parameters are
  in_param = {}
  # the tests that a loop's exits hang on: they decide how many times its body ran
  exits = lambda do |x, tests, out, kinds|
    next unless x.is_a?(Array)
    next if x[0] == "loop"
    out.concat(tests) if kinds.include?(x[0])
    inner = x[0] == "if" || x[0] == "switch" ? tests + [x[1]] : tests
    x.each { |y| exits.call(y, inner, out, kinds) }
  end
  walk = lambda do |x, tests|
    next unless x.is_a?(Array)
    case x[0]
    when "param"
      varying[x[1]] = true unless kernel
      in_param[x[1]] = true if kernel && head(x[3]) == "byval"
    when "let"
      writes[x[1]] << [x[3], tests, place += 1]
      e = x[3]
      in_param[x[1]] = true if e.is_a?(Array) && ((e[0] == "bitcast" && in_param.key?(e[2])) || (%w[offset index].include?(e[0]) && in_param.key?(e[1])))
    when "set" then writes[x[1]] << [x[2], tests, place += 1]
    when "store" then writes[x[2]] << [x[3], tests, place += 1] if us_slot?(x[2])
    when "goto" then gotos << [x[1], place += 1]
    when "label" then labels[x[1]] = (place += 1)
    end
    inner = tests
    if x[0] == "if" || x[0] == "switch"
      inner = tests + [x[1]]
    elsif x[0] == "loop"
      inner = tests.dup
      kinds = x.equal?(outer) ? ["continue"] : %w[break continue]
      x.drop(1).each { |y| exits.call(y, [], inner, kinds) }
    end
    x.each { |y| walk.call(y, inner) }
  end
  fn.each { |x| walk.call(x, []) }
  differs = lambda do |x|
    if x.is_a?(String)
      next true if varying.key?(x)
      next us_slot?(x) && !simple.key?(x)
    end
    next false unless x.is_a?(Array)
    case x[0]
    when "const" then next false
    when "call" then next true unless x[2].is_a?(String) && x[2].match?(US_UNIFORM_CALLS)
    when "load" then next true unless (us_slot?(x[2]) && simple.key?(x[2])) || in_param.key?(x[2])
    when "ptx-asm", "asm", "asm-block" then next true
    end
    x.drop(1).any? { |y| differs.call(y) }
  end
  # a struct parameter that the kernel may write (an address in it is more than read) is a variable like another
  written = lambda do |x|
    next false unless x.is_a?(Array)
    next false if x[0] == "param" || x[0] == "nonnull"
    e = x[0] == "let" ? x[3] : nil
    at = case x[0]
         when "load" then 2
         when "copy" then 3
         end
    if e.is_a?(Array) && in_param.key?(x[1])
      next e.each_with_index.any? { |y, k| k != (e[0] == "bitcast" ? 2 : 1) && (written.call(y) || (y.is_a?(String) && in_param.key?(y))) }
    end
    x.each_with_index.any? do |y, k|
      next written.call(y) if y.is_a?(Array)
      k != at && !(x[0] == "let" && k == 1) && y.is_a?(String) && in_param.key?(y)
    end
  end
  in_param = {} if !in_param.empty? && fn.any? { |x| written.call(x) }
  jumped = lambda do |at|
    gotos.any? do |l, g|
      to = labels[l]
      to.nil? || (g < to ? (g < at && at < to) : (to < at && at < g))
    end
  end
  writes.each { |k, l| varying[k] = true if l.length > 1 && l.any? { |w| jumped.call(w[2]) } }
  changed = true
  while changed
    changed = false
    writes.each do |k, l|
      next if varying.key?(k)
      next unless l.any? { |w| differs.call(w[0]) } || (l.length > 1 && l.any? { |w| w[1].any? { |c| differs.call(c) } })
      varying[k] = true
      changed = true
    end
  end
  varying
end

def us_unroll_marker?(x)
  x.is_a?(Array) && x[0] == "eval" && x.length == 2 && x[1].is_a?(Array) && x[1][0] == "call" &&
    x[1][2] == "&\"__nfcxx_unroll\""
end

# A #pragma unroll marker is for the loop of the for-block after it, (block (store $I V) (loop ...)) (pathb-ptx-emit's
# Fn::stmt). When that loop was unswitched, the for-block is (block (store $I V) (block (let %c ..) (if %c (then L')
# (else L'')))): it becomes the test with a marked for-block in each arm, so both copies are unrolled as the loop was.
def us_fix_markers(list, made)
  out = []
  i = 0
  while i < list.length
    a = list[i]
    b = list[i + 1]
    if us_unroll_marker?(a) && b.is_a?(Array) && b[0] == "block" && b.length == 3 && b[1].is_a?(Array) &&
       b[1][0] == "store" && (u = b[2]).is_a?(Array) && u[0] == "block" && u.length == 3 &&
       u[1].is_a?(Array) && u[1][0] == "let" && made.key?(u[1][1]) && u[2].is_a?(Array) && u[2][0] == "if" &&
       u[2][2].is_a?(Array) && u[2][2][0] == "then" && u[2][2].length == 2 &&
       u[2][3].is_a?(Array) && u[2][3][0] == "else" && u[2][3].length == 2
      init = b[1]
      arm = ->(side, l) { [side, copy_form(a), ["block", copy_form(init), l]] }
      out << ["block", u[1], ["if", u[2][1], arm.("then", u[2][2][1]), arm.("else", u[2][3][1])]]
      i += 2
      next
    end
    out << a
    i += 1
  end
  out
end

def unswitch_function(fn)
  return [0, fn] unless $device_module
  simple = us_named_only_slots(fn)
  return [0, fn] if simple.empty?
  st = { next: max_id(fn) + 1 }
  budget = (node_count(fn) * ($unswitch_max_growth - 1)).to_i
  made = {}
  count = 0
  varying = nil
  fn_acc = us_new_acc
  fn.each { |x| us_scan(x, fn_acc) if x.is_a?(Array) && x[0] != "slot" }
  fn_gotos = fn_acc[:gotos]
  outer = nil   # the outermost loop around the place, and us_varying for it
  rewrite = lambda do |x|
    return x unless x.is_a?(Array)
    if x[0] == "loop" && outer.nil?
      outer = x
      varying = nil
      z = rewrite.(x)
      outer = nil
      return z
    end
    y = x.map { |c| rewrite.(c) }   # nested loops first
    return us_fix_markers(y, made) unless y[0] == "loop"
    cand = us_candidate(y, simple, made, fn_gotos)
    return y unless cand
    slot, type, regs = cand
    if us_cross_thread?(y)
      varying = us_varying(fn, simple, outer) if varying.nil?
      return y if varying.key?(slot)
    end
    n = node_count(y)
    return y if n > UNSWITCH_MAX_NODES || n > budget
    budget -= n
    on = us_resolve(y, regs, "then")
    off = us_resolve(copy_form(y), regs, "else")
    # the registers the loop defines get fresh ids in the second copy; the others keep their names
    acc = us_new_acc
    us_scan(off, acc)
    map = {}
    atoms_flat(off).each { |a| map[a] = a if a.is_a?(String) && id_number(a) && !acc[:lets].key?(a) }
    map[:label_k] = "us#{count}" unless acc[:labels].empty?   # the copy's labels: NAME.iusN
    off = subst(off, map, st)
    unless acc[:labels].empty?
      map.delete(:label_k)
      renamed = us_new_acc
      us_scan(off, renamed)
      renamed[:gotos].each { |l, n| fn_gotos[l] += n }   # an enclosing loop counts the copy's gotos too
    end
    made.keys.each { |r| made[map[r]] = true if acc[:lets].key?(r) && map.key?(r) }
    c = "%#{st[:next]}"
    st[:next] += 1
    made[c] = true
    count += 1
    ["block", ["let", c, type, ["load", type, slot]], ["if", c, ["then", on], ["else", off]]]
  end
  out = us_fix_markers(fn.map { |x| x.is_a?(Array) && x[0] != "slot" ? rewrite.(x) : x }, made)
  [count, out]
end

# --runtime-unroll: an innermost loop whose trip count is not a constant runs two trips per round where two are left, so that
# the loads of both trips issue together (nvcc unrolls llama.cpp's mul_mat_vec_q dot-product loop so; each thread runs it two
# or three times, and the time is the loads' latency, paid once per round: 10.2 against 9.6 us for the q4_0 kernel of a
# 4864-column matrix with nvcc's own code built either way). The loop is the form try_unroll reads, (loop (body PREFIX
# (if %c (then) (else (break))) REST) (step V W STORE)), its counter a slot stepped by wadd or wsub of a constant and stored
# nowhere else, PREFIX only lets of arithmetic and of slot loads (the counter, or a slot the loop does not store and whose
# address is not taken). A signed counter counting up by a power of two runs its odd trip first and then two trips a round
# (ru_peeled); any other loop tests the next trip before REST:
#   (loop (body PREFIX (if %c (then) (else (break)))
#     (let %n T (OP T %x (const T C))) PREFIX' with the counter's loads replaced by %n, its test %c'
#     (if %c' (then REST STEP PREFIX'' REST'' STEP'') (else REST''' STEP''' (break)))) (step))
# The test is the one the next round would make (the same values, wrapping as it does), so the loop runs the trips it ran.
# A copy of REST is under a test: a barrier or warp operation in it would not be reached by the lanes on the other side, so a
# loop with a call other than of a pure intrinsic, an asm block, a label, a goto or a return is left alone, and so is one over
# RUNTIME_UNROLL_MAX_NODES nodes (the q4_0 kernel's loop with the fused gate, about 2700, stays rolled as nvcc's does). GPU
# device modules only (--device-module).
RUNTIME_UNROLL_MAX_NODES = 2000
RU_IMPURE_CALL = /sync|shfl|bar|vote|ballot|match|atomic|fence|activemask|clock|pdl|grid|cluster|launch_bounds|trap|printf|nanosleep/

def runtime_unroll_pass(forms, report)
  done = 0
  out = forms.map do |f|
    f = parse(tokenize(f))[0] if f.is_a?(String)
    next f unless head(f) == "function"
    n, g = runtime_unroll_function(f)
    done += n
    g
  end
  $stderr.write("pathb-ir-opt: runtime-unrolled #{done} loop(s)\n") if report
  out
end

def ru_no(k)
  $stderr.write("runtime-unroll: refused at #{k}\n") if $sroa_debug
  nil
end

# The counter's step: [slot register V, the stepped form (OP T V (const T C))] when step is (let V T (load T $S)) (let W T
# (OP T V (const T C))) (store T $S W) or (let V T (load T $S)) (store T $S (OP T V (const T C))), OP wadd or wsub (or
# their nadd and nsub, pathb-dump --nsw); else nil.
def ru_step(step, slot_atom, ty)
  return nil unless step.length >= 2 && head(step[0]) == "let" && step[0].length == 4 && step[0][2] == ty &&
                    step[0][3] == ["load", ty, slot_atom]
  v = step[0][1]
  if step.length == 3 && head(step[1]) == "let" && step[1].length == 4 && step[2] == ["store", ty, slot_atom, step[1][1]]
    op = step[1][3]
  elsif step.length == 2 && head(step[1]) == "store" && step[1].length == 4 && step[1][1] == ty && step[1][2] == slot_atom
    op = step[1][3]
  else
    return nil
  end
  return nil unless op.is_a?(Array) && %w[wadd wsub nadd nsub].include?(op[0]) && op.length == 4 && op[1] == ty && op[2] == v &&
                    unroll_const(op[3], ty)
  [v, op]
end

def ru_loop(loop_s, counter, escaped)
  return ru_no(1) if node_count(loop_s) > RUNTIME_UNROLL_MAX_NODES
  forms = all_forms(loop_s[1..-1])
  return ru_no(2) if forms.any? { |y| %w[loop label goto return asm-block switch set].include?(head(y)) }
  return ru_no(3) if forms.any? { |y| head(y) == "call" && !(y[2].is_a?(String) && y[2].start_with?("&\"__nfcxx_") && y[2] !~ RU_IMPURE_CALL) }
  body = loop_s[1].drop(1)
  step = loop_s[2].drop(1)
  j = body.index { |x| head(x) == "if" && x.length == 4 && x[2] == ["then"] && x[3] == ["else", ["break"]] }
  return ru_no(4) if j.nil?
  prefix = body[0...j]
  suffix = body[(j + 1)..-1]
  return ru_no(5) if has_jump?(prefix) || has_jump?(suffix) || has_jump?(step) || suffix.empty?
  cond = body[j][1]
  cdef = prefix.find { |x| head(x) == "let" && x[1] == cond }
  return ru_no(6) unless cdef && cdef.length == 4 && UNROLL_CMP.key?(head(cdef[3])) && cdef[3].length == 4 &&
                         UNROLL_INT.key?(cdef[3][1])
  ty = cdef[3][1]
  # the counter: an operand of the test loaded from the slot the step stores
  slot_atom = nil
  sv = nil
  [cdef[3][2], cdef[3][3]].each do |o|
    next unless o.is_a?(String) && slot_atom.nil?
    d = prefix.find { |x| head(x) == "let" && x[1] == o }
    next unless d && d.length == 4 && d[2] == ty && head(d[3]) == "load" && d[3].length == 3 && d[3][1] == ty && us_slot?(d[3][2])
    sv = ru_step(step, d[3][2], ty)
    slot_atom = d[3][2] if sv
  end
  return ru_no(7) unless slot_atom
  slot = unq(slot_atom)
  return ru_no(8) if escaped[slot] || stores_slot?(prefix, slot) || stores_slot?(suffix, slot)
  xreg = prefix.find { |x| head(x) == "let" && x.length == 4 && x[3] == ["load", ty, slot_atom] }[1]
  # PREFIX: lets of arithmetic and of loads of slots that the loop does not store and whose address is not taken
  loop_stores = {}
  forms.each { |y| loop_stores[y[2]] = true if head(y) == "store" && y.length >= 3 && us_slot?(y[2]) }
  ok = prefix.all? do |x|
    head(x) == "let" && x.length == 4 && all_forms(x[3]).all? do |y|
      next false if head(y) == "call"
      next true unless head(y) == "load"
      y.length == 3 && us_slot?(y[2]) && !escaped[unq(y[2])] && (y[2] == slot_atom || !loop_stores[y[2]])
    end
  end
  return ru_no(9) unless ok
  peeled = ru_peeled(prefix, body[j], suffix, step, cdef, xreg, sv, ty, counter)
  return peeled if peeled
  # the next trip's test, before REST: PREFIX with the counter's loads replaced by the stepped value
  counter[:n] += 1
  nreg = "%#{counter[:n]}"
  stepped = [sv[1][0], ty, xreg, sv[1][3]]
  guard = rename_copy(prefix.map { |x| x[3] == ["load", ty, slot_atom] ? ["let", x[1], ty, nreg] : x }, counter)
  gcond = guard[prefix.index(cdef)][1]   # rename_copy keeps the statements in their order
  pair = suffix + step + rename_copy(prefix + suffix + step, counter)
  last = rename_copy(suffix + step, counter) + [["break"]]
  new_body = ["body"] + prefix + [body[j], ["let", nreg, ty, stepped]] + guard +
             [["if", gcond, ["then"] + pair, ["else"] + last]]
  ["loop", new_body, ["step"]]
end

RU_UNSIGNED = { "int" => "unsigned_int", "long" => "unsigned_long", "long_long" => "unsigned_long_long" }.freeze

# A signed counter that counts up to its bound by a power of two (x < N, x += C): the trips left are (N - 1 - x) / C + 1 when
# the counter does not overflow, which signed arithmetic may not in C++: the step must be marked so (nadd, pathb-dump
# --nsw; a wrapping wadd, as with NFCXX_CUDA_NSW=0, takes ru_loop's test before each trip instead). The
# first trip then runs alone when the count is odd, and the loop runs two trips a round with one test, as nvcc's code
# does: (block (block PREFIX' (if %c' (then PARITY (if %odd (then REST' STEP') (else))) (else)))
# (loop (body PREFIX (if %c (then) (else (break))) REST STEP PREFIX'' REST'' STEP'') (step))). With the odd trip first,
# mul_mat_vec_q's q4_0 kernel of 4864 columns takes 9.64 us, as nvcc's, against 10.06 with the odd trip last (nvcc's own
# code written either way: 9.65 and 9.81). Any other loop: nil (ru_loop tests the next trip before each body instead).
def ru_peeled(prefix, test, suffix, step, cdef, xreg, sv, ty, counter)
  ut = RU_UNSIGNED[ty]
  c = unroll_const(sv[1][3], ty)
  return nil unless ut && cdef[3][0] == "lt.s" && cdef[3][2] == xreg && cdef[3][3] != xreg && sv[1][0] == "nadd" &&
                    c && c > 0 && (c & (c - 1)).zero?
  i = prefix.index(cdef)
  p0 = rename_copy(prefix, counter)
  c0 = p0[i][1]
  x0 = p0[i][3][2]
  n0 = p0[i][3][3]
  ids = []
  7.times do
    counter[:n] += 1
    ids << "%#{counter[:n]}"
  end
  one = ["const", ut, "1"]
  parity = [["let", ids[5], ut, ["iconv", ut, n0]],
            ["let", ids[6], ut, ["iconv", ut, x0]],
            ["let", ids[0], ut, ["wsub", ut, ids[5], ids[6]]],
            ["let", ids[1], ut, ["wsub", ut, ids[0], one]],
            ["let", ids[2], ut, ["cshr", ut, ids[1], ["const", "int", (c.bit_length - 1).to_s]]],
            ["let", ids[3], ut, ["and", ut, ids[2], one]],
            ["let", ids[4], "bool", ["eq", ut, ids[3], ["const", ut, "0"]]],
            ["if", ids[4], ["then"] + rename_copy(suffix + step, counter), ["else"]]]
  peel = ["block"] + p0 + [["if", c0, ["then"] + parity, ["else"]]]
  pair = ["loop", ["body"] + prefix + [test] + suffix + step + rename_copy(prefix + suffix + step, counter), ["step"]]
  ["block", peel, pair]
end

def runtime_unroll_function(fn)
  return [0, fn] unless $device_module
  escaped = unroll_escaped_slots(fn.drop(2))
  counter = { n: max_id(fn) }
  count = 0
  # the loops a #pragma unroll asks to unroll whole (the for-block after the marker, us_fix_markers): the scalar
  # replacement unrolls those of at most UNROLL_MAX trips, and the emitter the others (Fn::unroll_loop), whose copies make
  # the indices of per-thread arrays constants: runtime-unrolled, mul_mat_vec_q's tmp[j][i] for 5 columns went to the
  # frame (15.3 -> 25.1 us)
  marked = {}
  find = lambda do |x|
    return unless x.is_a?(Array)
    x.each_with_index do |a, i|
      b = x[i + 1]
      if us_unroll_marker?(a) && b.is_a?(Array) && b[0] == "block"
        l = b.find { |c| c.is_a?(Array) && c[0] == "loop" }
        marked[l.object_id] = true if l
      end
      find.(a)
    end
  end
  find.(fn)
  rewrite = lambda do |x|
    return x unless x.is_a?(Array)
    skip = marked[x.object_id]
    y = x.map { |c| rewrite.(c) }   # nested loops first: only an innermost loop is unrolled
    return y unless !skip && head(y) == "loop" && y.length == 3 && head(y[1]) == "body" && head(y[2]) == "step"
    r = ru_loop(y, counter, escaped)
    return y unless r
    count += 1
    r
  end
  out = fn.take(2) + fn.drop(2).map { |x| x.is_a?(Array) && x[0] != "slot" ? rewrite.(x) : x }
  [count, out]
end

def main(argv)
  $sroa_debug = false
  $pass_unroll = true
  $pass_cprop = true
  $pass_fold_unit = true
  inline = false
  sroa = false
  max_depth = 4
  report = false
  forward = false
  strip_eh = false
  strip_leaf = false
  shrink_eh = false
  hoist = false
  unswitch = false
  runtime_unroll = false
  prune = nil
  drop = nil
  jobs = default_jobs
  file = nil
  argv.each do |a|
    if a == "--inline"
      inline = true
    elsif a == "--sroa"
      sroa = true
    elsif a == "--no-unroll"
      $pass_unroll = false
    elsif a.start_with?("--unroll-in=")
      $unroll_in = a[12..-1]
    elsif a.start_with?("--unroll-cap-in=")
      $unroll_cap_in = a[16..-1]
    elsif a.start_with?("--unroll-limit=")
      $unroll_limit = a[15..-1].to_i
      $unroll_done = 0
    elsif a == "--no-cprop"
      $pass_cprop = false
    elsif a == "--no-fold-unit"
      $pass_fold_unit = false
    elsif a.start_with?("--max-depth=")
      max_depth = a[12..-1].to_i
    elsif a.start_with?("--max-callee=")
      $inline_max_callee = a[13..-1].to_i
    elsif a.start_with?("--tiers=")
      $inline_tiers = a[8..-1].split(",").map(&:to_i)
    elsif a.start_with?("--max-tiny=")
      $inline_tiny = a[11..-1].to_i
    elsif a.start_with?("--cost=")
      $inline_cost = a[7..-1] == "nodes" ? :nodes : :weighted
    elsif a.start_with?("--max-caller=")
      $inline_max_caller = a[13..].to_i
    elsif a.start_with?("--big-caller=")
      $inline_big_caller = a[13..].to_i

    elsif a == "--device-module"
      $device_module = true
    elsif a.start_with?("--max-growth=")
      $inline_max_growth = a[13..-1].to_f
    elsif a.start_with?("--max-plain-growth=")
      $inline_max_plain_growth = a[19..-1].to_f
    elsif a.start_with?("--inline-policy=")
      v = a[16..-1]
      $inline_policy = v == "always" ? :always : (v == "never" ? :never : policy_load(v))
    elsif a == "--inline-trace"
      $inline_trace = true
    elsif a.start_with?("--inline-decisions=")
      read_text(a[19..-1]).each_line do |l|
        kv = l.chomp.split("\t")
        $inline_overrides[kv[0]] = kv[1] if kv.length == 2
      end
    elsif a.start_with?("--policy-max-growth=")
      $inline_policy_growth = a[20..-1].to_f
    elsif a == "--scope-facts"
      $scope_facts = true
    elsif a == "--report"
      report = true
    elsif a == "--forward"
      forward = true
    elsif a == "--strip-eh"
      strip_eh = true
    elsif a == "--strip-leaf-eh"
      strip_leaf = true
    elsif a == "--shrink-eh-frames"
      shrink_eh = true
    elsif a == "--hoist-pure"
      hoist = true
    elsif a == "--unswitch"
      unswitch = true
    elsif a == "--runtime-unroll"
      runtime_unroll = true
    elsif a.start_with?("--nothrow-extern=")
      $nothrow_extra.concat(a[17..-1].split(","))
    elsif a.start_with?("--jobs=")
      jobs = a[7..-1].to_i
    elsif a.start_with?("--prune-unreachable=")
      prune = a[20..-1]
    elsif a == "--prune-unused"
      prune = UNUSED_ROOTS
    elsif a.start_with?("--kernel-roots=")
      # a file of the kernels' IR names, one a line (the CUDA driver's <dev>.kernels): the functions they do not reach are
      # dropped before the passes and again after the inliner (a template instance that only a folded dispatch table named)
      prune = read_text(a[15..-1]).split("\n").reject { |l| l.empty? }
    elsif a == "--no-prune"
      prune = false
    elsif a.start_with?("--drop-imported=")
      # a file of function names, one a line: the copies that -flto=thin gave this unit of functions another unit defines
      # (scripts/pathb-lto-thin.rb). They are here for the inliner; after it they go, and a call that stayed is a call of
      # the other unit's definition, as it was before the import.
      drop = {}
      read_text(a[16..-1]).split("\n").each { |l| drop[l] = true unless l.empty? }
      $inline_imported = drop
    elsif a.start_with?("--unit-budgets=")
      $inline_unit_of = {}
      read_text(a[15..-1]).split("\n").each do |l|
        k = l.index("\t")
        $inline_unit_of[l[(k + 1)..-1]] = l[0, k] if k
      end
    elsif a == "-" || !a.start_with?("--")
      file = a
    else
      $stderr.write("usage: pathb-ir-opt.rb [--inline] [--max-depth=N] [--report] [FILE.ir | -] > out.ir\n")
      return 1
    end
  end
  $sroa_debug = report
  unless inline || sroa || forward || strip_eh || strip_leaf || shrink_eh || prune || hoist || unswitch || runtime_unroll || drop
    $stderr.write("pathb-ir-opt: no pass selected (--prune-unreachable=S, --strip-eh, --inline, --sroa, --forward)\n")
    return 1
  end
  $inline_jobs = jobs   # the workers of prune_names and inline_prefetch (scripts/pathb-ir-opt-par.rb)
  begin
    forms = parse(tokenize(read_text(file)))
    # A SYCL device module (entry kernels named __nfcxx_sycl_entry_, the emitters' roots) drops its unreachable functions
    # before --inline or --sroa unless --no-prune is given: they are most of the module (host code of the same TU), and the
    # passes and every later stage would spend their time on them.
    if prune.nil? && (inline || sroa) && forms.any? { |f| head(f) == "function" && f[1].include?(SYCL_ENTRY) }
      prune = SYCL_ENTRY
    end
    forms = prune_pass(forms, prune, report) if prune
    forms = strip_eh_pass(forms, report) if strip_eh
    forms = strip_leaf_eh_pass(forms, report) if strip_leaf
    forms = inline_pass(forms, max_depth, report) if inline
    forms = forms.reject { |f| head(f) == "function" && drop[unq(f[1])] } if drop
    # the callees that the inliner copied into every caller are not reached any more: the passes below would analyse them
    # for nothing (they are more than half of a link-time module's functions). The pruning after them still runs.
    forms = prune_pass(forms, prune, false) if prune && inline
    # the calls the inliner exposed, and the pure calls of loops (hoist_pure_pass)
    forms = hoist_pure_pass(forms, report) if hoist
    # a function whose calls were all inlined (or are atomics) is a leaf now: its frames, and those of the bodies copied into it
    forms = strip_leaf_eh_pass(forms, report) if strip_leaf && inline
    forms = drop_unused_guards_pass(forms, report) if strip_leaf
    # the callees that the inliner copied into every caller are not reached any more
    forms = prune_pass(forms, prune, report) if prune && inline
    forms = shrink_eh_frames_pass(forms, report) if shrink_eh
    $unswitched = nil
    $const_tables = const_tables(forms) if $device_module
    forms = sroa_pass(forms, jobs, unswitch) if sroa
    # after the scalar replacement has unrolled the loops it unrolls; the workers of pathb-ir-opt-par.rb have done it already
    # when they set $unswitched
    if unswitch && $unswitched
      $stderr.write("pathb-ir-opt: unswitched #{$unswitched} loop(s)\n") if report
    elsif unswitch
      forms = unswitch_pass(forms, report)
    end
    # after unswitching, which leaves each copy of a loop smaller than the loop was
    forms = runtime_unroll_pass(forms, report) if runtime_unroll
    # a worker's function comes back as its text; a later pass reads forms
    forms = forms.map { |f| f.is_a?(String) ? parse(tokenize(f))[0] : f } if forward
    forms = forward_pass(forms, report) if forward
  rescue BadIR => e
    $stderr.write("error: #{e.message}\n")
    return 1
  end
  forms.each do |f|
    if f.is_a?(String)   # a function as its text (the workers of pathb-ir-opt-par.rb)
      $stdout.write(f)
      $stdout.write("\n")
    else
      $stdout.write(show_to(+"", f) << "\n")
    end
  end
  0
end

unless $pathb_ir_opt_lib
  rc = main(ARGV)
  exit(rc) if rc != 0
end
