# Path B: emit Bento, the shading language of Shokado (https://github.com/shokado/shokado), from the nfcxx mid-level IR
# text, for the SYCL path (docs/notes/sycl-shokado.md). Shokado compiles the Bento to SPIR-V, DXIL, AIR (Metal) or GLSL.
#
# Usage: ruby scripts/pathb-bento-emit.rb [--manifest=FILE] [FILE.ir | -] > out.bento
#
# Exit status: 0 the Bento was written; 3 refused (a node, type or form not handled yet, reason on stderr); 1 malformed IR.
#
# The IR reader, the static image, the function-pointer folding and the kernel discovery are those of
# scripts/pathb-wgsl-emit.rb (loaded as a library); this file replaces the lowering. The memory model is the WGSL one: an IR
# pointer is a u32 whose top two bits name the memory.
#   00  the heap: storage buffer 0, `h`; byte i is address HEAP_BASE + i. Word 1 is the trap flag.
#   01  work-group memory, `w`: WG_WORDS words of local_accessor storage, then 256 words of scratch for the group algorithms.
#   10  the invocation's stack, `s` (a thread array): a 64-byte header (the ids and ranges, below), then the IR slots that need
#       an address, laid out statically from the call graph.
#   11  the kernel's closure object, storage buffer 1, `c` (read-only: a store traps with code 7).
# Every function takes the four memories as its first parameters (Bento passes references, not pointers).
#
# The output is a template: the runtime (lib/sycl/include/sycl/rt_shokado.hpp) replaces @WGX@, @WGY@, @WGZ@ (the work-group
# size), @WG_WORDS@ (local_accessor words) and @STATIC_BASE@ (the address of the static region) and compiles it with Shokado
# for each work-group size it dispatches. scripts/sycl-build.rb compiles it once with placeholder values to check it.
#
# Uniformity. Bento checks that a barrier is reached in work-group uniform control flow, by qualifiers the program writes:
# `thread if` (may diverge) and `workgroup if` (asserted uniform), the same for `for`. A construct gets `workgroup` when it
# contains a barrier (directly or through a call), or a jump out of a construct that is itself `workgroup` (a loop with a
# barrier, left by a break); everything else is `thread`. SYCL requires a barrier to be reached by the whole work-group, so
# the assertion holds for a correct program.
#
# Checked operations set the trap flag (atomic max into heap word 1, the codes of pathb-wgsl-emit.rb) and go on with a
# defined value: a division by zero divides by 1, a shift count is masked.

# The WGSL emitter's IR reader, static image and kernel discovery: its source without the closing main call (the tail the
# bc2cpp script world, tests/bc2cpp/run_pathb_wgsl_emit.sh, strips the same way), evaluated at the top level.
WGSL_EMIT_PATH = File.join(__dir__, "pathb-wgsl-emit.rb")
WGSL_EMIT_TAIL = "rc = main(ARGV)\nexit(rc) if rc != 0\n"
wgsl_emit_src = File.read(WGSL_EMIT_PATH)
raise "#{WGSL_EMIT_PATH} no longer ends with its main call" unless wgsl_emit_src.end_with?(WGSL_EMIT_TAIL)
eval(wgsl_emit_src.delete_suffix(WGSL_EMIT_TAIL), TOPLEVEL_BINDING, WGSL_EMIT_PATH)

STACK_HEADER = 64   # bytes of the stack before the first frame: gid, lid, wid, the global range (words 0..11), the arena's high word (12),
                    # the sub-group size (13), the linear local id (14), the index of the heap's last word (15)

# The stack word of each SYCL value (a load from the thread array `s`)
B_SYCL_VALUES = {
  "__nfcxx_sycl_gid_x" => "s[0]", "__nfcxx_sycl_gid_y" => "s[1]", "__nfcxx_sycl_gid_z" => "s[2]",
  "__nfcxx_sycl_lid_x" => "s[3]", "__nfcxx_sycl_lid_y" => "s[4]", "__nfcxx_sycl_lid_z" => "s[5]",
  "__nfcxx_sycl_group_x" => "s[6]", "__nfcxx_sycl_group_y" => "s[7]", "__nfcxx_sycl_group_z" => "s[8]",
  "__nfcxx_sycl_grange_x" => "s[9]", "__nfcxx_sycl_grange_y" => "s[10]", "__nfcxx_sycl_grange_z" => "s[11]",
  "__nfcxx_sycl_lrange_x" => "WGX", "__nfcxx_sycl_lrange_y" => "WGY", "__nfcxx_sycl_lrange_z" => "WGZ",
  "__nfcxx_sycl_closure" => "(0xc0000000 as u32)", "__nfcxx_sycl_local_base" => "(0x40000000 as u32)",
  "__nfcxx_sycl_sg_size" => "s[13]",   # 16, or the kernel's [[sycl::reqd_sub_group_size(N)]] (set by the entry)
  "__nfcxx_sycl_scratch" => "((0x40000000 as u32) + WG_WORDS * 4)",
}

# detail::math_op numbers (sycl.hpp) => Bento; X, Y, Z are the operands
B_SYCL_MATH = {
  1 => "std::sqrt(X)", 2 => "std::exp(X)", 3 => "std::log(X)", 4 => "std::sin(X)", 5 => "std::cos(X)", 6 => "std::tan(X)",
  7 => "std::abs(X)", 8 => "std::floor(X)", 9 => "std::ceil(X)", 10 => "std::trunc(X)",
  11 => "(std::sign(X) * std::floor(std::abs(X) + 0.5))", 12 => "std::inverse_sqrt(X)", 13 => "std::exp2(X)",
  14 => "std::log2(X)", 15 => "std::asin(X)", 16 => "std::acos(X)", 17 => "std::atan(X)", 18 => "std::sinh(X)",
  19 => "std::cosh(X)", 20 => "std::tanh(X)",
  32 => "std::pow(X, Y)", 33 => "std::min(X, Y)", 34 => "std::max(X, Y)", 35 => "std::atan(X, Y)",
  36 => "(X - Y * std::trunc(X / Y))",
  37 => "std::uint_bits_to_float((std::float_bits_to_uint(X) & 0x7fffffff) | (std::float_bits_to_uint(Y) & 0x80000000))",
  21 => "m_erf(X)", 22 => "m_expm1(X)", 23 => "m_log1p(X)",
  48 => "std::fma(X, Y, Z)", 49 => "std::clamp(X, Y, Z)", 50 => "std::mix(X, Y, Z)",
}

B_LIBM_F32 = {
  "sqrtf" => 1, "expf" => 2, "logf" => 3, "sinf" => 4, "cosf" => 5, "tanf" => 6, "fabsf" => 7, "floorf" => 8, "ceilf" => 9,
  "truncf" => 10, "roundf" => 11, "exp2f" => 13, "log2f" => 14, "asinf" => 15, "acosf" => 16, "atanf" => 17, "sinhf" => 18,
  "coshf" => 19, "tanhf" => 20, "powf" => 32, "fminf" => 33, "fmaxf" => 34, "atan2f" => 35, "fmodf" => 36, "copysignf" => 37,
  "fmaf" => 48,
}.map { |k, v| [k, B_SYCL_MATH[v]] }.to_h
B_LIBM_F32["hypotf"] = "std::sqrt(X * X + Y * Y)"
B_LIBM_F32["log10f"] = "(std::log(X) * 0.4342944819)"
B_LIBM_F32.keys.each { |k| B_LIBM_F32["__builtin_" + k] = B_LIBM_F32[k] }
B_LIBM_F32["__nfcxx_sycl_h2f"] = "std::unpack_half2x16(X).x"
B_LIBM_F32["__nfcxx_sycl_f2h"] = "std::pack_half2x16(f32x2 { X, 0.0 })"

MEM_PARAMS = "h: &storage [array; _]u32, c: &storage [array; _]u32, w: &workgroup [array; WG_ALL]u32, s: &thread [array; STK_WORDS]u32"
MEM_ARGS = "h, c, w, s"
BARRIER_NAMES = %w[__nfcxx_sycl_barrier __nfcxx_sycl_sg_barrier].freeze
# Sub-group shuffles go through work-group memory with barriers (sg_shuffle in the prelude), so they count as barriers for
# uniformity: a sub-group of sycl.hpp is a block of consecutive local ids, which a hardware sub-group need not be.
SHUFFLE_NAMES = { "__nfcxx_sycl_sg_shuffle_u32" => "sg_shuffle", "__nfcxx_sycl_sg_shuffle_xor_u32" => "sg_shuffle_xor" }.freeze
SUBGROUP_SIZE = 16

# ------------------------------------------------------------------ Bento spelling of values

module BentoSpell
  def wt(t)
    case t[0]
    when "ptr" then "u32"
    when "int" then t[3] ? "b32" : (t[1] == 8 ? (t[2] ? "i64" : "u64") : (t[2] ? "i32" : "u32"))
    when "float"
      raise Refused, "double (Bento has no f64)" unless t[1] == 4
      "f32"
    else raise Refused, "value of type #{t[0]}"
    end
  end

  def zero_of(t)
    case wt(t)
    when "b32" then "false"
    when "f32" then "0.0"
    when "i32" then "(0 as i32)"
    when "i64" then "(0 as i64)"
    when "u64" then "(0 as u64)"
    else "(0 as u32)"
    end
  end

  # the u32 of the low bits of e (a 64-bit integer is truncated)
  def bits_of(e, t)
    return "(#{e} as u32)" if bool_ty?(t)
    return "std::float_bits_to_uint(#{e})" if t[0] == "float"
    return "(#{e} as u32)" if t[0] == "int" && (t[2] || t[1] == 8)
    e
  end

  def from_bits(e, t)
    return "(#{e} != 0)" if bool_ty?(t)
    return "std::uint_bits_to_float(#{e})" if t[0] == "float"
    return e if t[0] == "ptr"
    sz = t[1]
    return t[2] ? "((#{e} as u64) as i64)" : "(#{e} as u64)" if sz == 8
    if sz >= 4
      t[2] ? "(#{e} as i32)" : e
    else
      sh = (4 - sz) * 8
      t[2] ? "((((#{e}) << #{sh}) as i32) >> #{sh})" : "((#{e}) & #{sz == 1 ? '0xff' : '0xffff'})"
    end
  end

  def canon(e, t)
    return e if t[0] != "int" || t[3] || t[1] >= 4
    from_bits(bits_of(e, t), t)
  end

  def int_lit(t, v)
    return (v != 0 ? "true" : "false") if bool_ty?(t)
    return "(0 as u32)" if t[0] == "ptr" && v == 0
    if t[0] == "int" && t[1] == 8
      v &= 0xffffffffffffffff
      return "(#{v} as u64)" unless t[2]
      return v >= (1 << 63) ? "((#{v} as u64) as i64)" : "(#{v} as i64)"
    end
    bits = [t[1] || 4, 4].min * 8
    v &= (1 << bits) - 1
    if t[0] == "int" && t[2]
      v -= (1 << bits) if v >= (1 << (bits - 1))
      return "((0x80000000 as u32) as i32)" if v == -2147483648
      return v < 0 ? "((#{v}) as i32)" : "(#{v} as i32)"
    end
    "(#{v} as u32)"
  end

  def float_lit(text)
    return "std::uint_bits_to_float(0x7f800000 as u32)" if text == "+Infinity" || text == "Infinity"
    return "std::uint_bits_to_float(0xff800000 as u32)" if text == "-Infinity"
    ok = text.count("0123456789") > 0
    text.each_char { |ch| ok = false unless "0123456789.eE+-".include?(ch) }
    raise Refused, "float constant #{text}" unless ok
    t = text.include?(".") || text.include?("e") || text.include?("E") ? text : text + ".0"
    t = "0" + t if t.start_with?(".")
    t = t.sub(/\A-\./, "-0.")
    t.start_with?("-") ? "(#{t})" : t
  end
end

class BMod < Mod
  # IR struct name => true for the empty ABI types (abi-type ... (empty)). A static object of one has no members, so its zero
  # bytes are its whole value and no dynamic initializer can change them: a lambda closure with no captures, or a functor
  # such as sycl::plus<T>. The WGSL emitter's static_image refuses every zero-initialized object; these are taken out of its
  # walk (their bytes stay zero), as pathb-spirv-emit.rb lowers them.
  def empty_types
    @empty_types ||= {}
  end

  def static_image
    order = @static_order
    @static_order = order.reject do |name|
      g = @globals[name]
      g && head_of(g[2]) == "struct" && empty_types[g[2][1].to_s]
    end
    super
  ensure
    @static_order = order
  end

  def static_addr(name)
    super
    "(STATIC_BASE + (#{@statics[name]} as u32))"
  end

  # Work-group statics (syclex::work_group_static<T>): the object, a slot whose struct type names work_group_static, is one
  # per work-group, so it lives in work-group memory after the shuffle area and its address is a tag-01 pointer. wgs maps
  # [function name, slot name] => byte offset in that region. A function's statics start after those of every function laid
  # out before it that some kernel reaches together with it (wgs_groups: per kernel, the functions it reaches), so statics no
  # kernel uses together share offsets; wgs_words(fns) is the region's size in words for a kernel reaching fns. The region's
  # size is the template's @WGS_WORDS@, which the runtime fills per kernel from the manifest's fourth column.
  attr_accessor :wgs_groups

  def wgs
    return @wgs if @wgs
    @wgs = {}
    @wgs_ends = {}
    @defs.each do |fname, form|
      next unless form.is_a?(Array)
      list = form.select { |f| head_of(f) == "slot" && f.length == 5 && head_of(f[2]) == "struct" && wgs_type?(f[2]) }
      next if list.empty?
      peers = @wgs_groups ? @wgs_groups.select { |g| g.include?(fname) }.flatten.uniq : @wgs_ends.keys
      off = peers.map { |n| @wgs_ends[n] || 0 }.max || 0
      list.each do |f|
        align = [as_int(f[4]), 4].max
        off = (off + align - 1) / align * align
        @wgs[[fname, f[1].to_s]] = off
        off += as_int(f[3])
      end
      @wgs_ends[fname] = off
    end
    @wgs
  end

  def wgs_words(fns)
    wgs
    ((fns.map { |n| @wgs_ends[n] || 0 }.max || 0) + 3) / 4
  end

  def wgs_type?(t)
    return t.to_s.include?("work_group_static") if t.is_a?(String) || t.is_a?(IRStr)
    t.is_a?(Array) && t.any? { |y| wgs_type?(y) }
  end
end

# ------------------------------------------------------------------ functions

class BFn < Fn
  include BentoSpell
  attr_accessor :uniform   # the function reaches a barrier: calls of it need work-group uniformity


  def frame_base
    STACK_HEADER + @base
  end

  # registers and locals: declared at the top with a zero value (Bento wants a value)
  def decl_text(v, wty)
    zero = { "b32" => "false", "f32" => "0.0", "i32" => "(0 as i32)", "u32" => "(0 as u32)", "i64" => "(0 as i64)",
             "u64" => "(0 as u64)" }[wty]
    "let #{v}: #{wty} = #{zero};"
  end

  def trap(code)
    emit("trap(#{MEM_ARGS}, #{code});")
  end

  def emit_if(q, cond)
    emit("#{q} if #{cond} {")
  end

  # ---- uniformity: which statements reach a barrier, which jumps leave which constructs

  def uniform_call?(x)
    return false unless head_of(x) == "call" && x[2].is_a?(IRSym) && x[2].sig == "&"
    n = x[2].name
    return true if BARRIER_NAMES.include?(n) || SHUFFLE_NAMES.key?(n)
    f = @mod.fns[n]
    f.is_a?(BFn) && f.uniform
  end

  def reaches_barrier?(x)
    return false unless x.is_a?(Array)
    return true if uniform_call?(x)
    x.any? { |y| reaches_barrier?(y) }
  end

  # does the function body reach a barrier (for the call-graph fixpoint)
  def body_uniform?
    @body.any? { |s| reaches_barrier?(s) }
  end

  # The targets of the jumps in x that leave it, as seen from the current construct (@ctx): a frame, or :fn for a return.
  # A break is caught by a loop or switch nested in x, a continue only by a nested loop.
  def jump_targets(x, acc, brk_depth = 0, loop_depth = 0)
    return acc unless x.is_a?(Array)
    case head_of(x)
    when "return" then acc << :fn
    when "break" then acc << (@ctx[-1] || :fn) if brk_depth == 0
    when "continue" then acc << (@ctx.reverse.find { |f| f[:kind] == :loop } || :fn) if loop_depth == 0
    when "goto"
      ent = @labels[x[1].to_s]
      acc << (ent ? ent[0] : :fn)   # a label not seen yet: treated as leaving the function (the conservative answer)
    when "loop" then x.drop(1).each { |y| jump_targets(y, acc, brk_depth + 1, loop_depth + 1) }
    when "switch" then x.drop(1).each { |y| jump_targets(y, acc, brk_depth + 1, loop_depth) }
    else x.each { |y| jump_targets(y, acc, brk_depth, loop_depth) }
    end
    acc
  end

  # the qualifier of a construct whose statements are x: work-group uniform when it reaches a barrier, or when it holds a jump
  # out of a work-group uniform construct (a return from a function that reaches a barrier counts as one)
  def qual(x)
    return "workgroup" if reaches_barrier?(x)
    uniform_target = jump_targets(x, []).any? { |t| t == :fn ? @uniform : t[:q] == "workgroup" }
    uniform_target ? "workgroup" : "thread"
  end

  # ---- operands

  def operand(x)
    if x.is_a?(String) && x.start_with?("%")
      r = @regs[x]
      raise BadIR, "register #{x} is used before it is set" if r.nil?
      return r
    end
    h = head_of(x)
    if h == "const"
      ty = parse_type(x[1])
      return [float_lit(x[2].to_s), ty] if ty[0] == "float"
      return [int_lit(ty, as_int(x[2])), ty]
    end
    return ["(0 as u32)", ["ptr"]] if h == "null"
    return operand(x[2]) if h == "sret" || h == "byval"
    if x.is_a?(IRSym) && x.sig == "$"
      woff = @mod.wgs[[@name, x.name]]
      return ["(0x40000000 + (WG_WORDS + 256 + SH_WORDS) * 4 + (#{woff} as u32))", ["ptr"]] if woff
      off = @slots[x.name]
      raise Refused, "address of the scalar slot #{x.name}" if off.nil? && @locals.key?(x.name)
      raise BadIR, "slot #{x.name} is not declared" if off.nil?
      return ["(#{0x80000000 + frame_base + off} as u32)", ["ptr"]]
    end
    return [@mod.static_addr(x.name), ["ptr"]] if x.is_a?(IRSym) && x.sig == "@"
    raise Refused, "address of function #{x.name}" if x.is_a?(IRSym) && x.sig == "&"
    raise Refused, "operand #{form_text(x)}"
  end

  # ---- memory

  def load_expr(a, ty, _cl = false)
    return "std::uint_bits_to_float(ld32(#{MEM_ARGS}, #{a}))" if ty[0] == "float"
    return "(ld8(#{MEM_ARGS}, #{a}) != 0)" if bool_ty?(ty)
    return from_bits("ld8(#{MEM_ARGS}, #{a})", ty) if ty[0] == "int" && ty[1] == 1
    return from_bits("ld16(#{MEM_ARGS}, #{a})", ty) if ty[0] == "int" && ty[1] == 2
    if ty[0] == "int" && ty[1] == 8
      w = "(ld32(#{MEM_ARGS}, #{a}) as u64) | ((ld32(#{MEM_ARGS}, #{a} + 4) as u64) << 32)"
      return ty[2] ? "((#{w}) as i64)" : "(#{w})"
    end
    from_bits("ld32(#{MEM_ARGS}, #{a})", ty)
  end

  def store_stmt(a, ty, v)
    if ty[0] == "float"
      emit("st32(#{MEM_ARGS}, #{a}, std::float_bits_to_uint(#{v}));")
    elsif bool_ty?(ty)
      emit("st8(#{MEM_ARGS}, #{a}, (#{v} as u32));")
    elsif ty[0] == "int" && ty[1] == 1
      emit("st8(#{MEM_ARGS}, #{a}, #{bits_of(v, ty)});")
    elsif ty[0] == "int" && ty[1] == 2
      emit("st16(#{MEM_ARGS}, #{a}, #{bits_of(v, ty)});")
    else
      emit("st32(#{MEM_ARGS}, #{a}, #{bits_of(v, ty)});")
      if ty[0] == "ptr" || (ty[0] == "int" && ty[1] == 8)
        # a pointer into the heap keeps the high word of the USM arena's host address (stack word 12), so that the host can
        # follow a pointer a kernel stored (usm_ptr.cpp); other pointers and integers are zero- or sign-extended
        hi = ty[0] == "ptr" ? "ptr_hi(#{MEM_ARGS}, #{v})" : "(((#{v} as u64) >> 32) as u32)"
        emit("st32(#{MEM_ARGS}, #{a} + 4, #{hi});")
      end
    end
  end

  def copy_stmt(d, src, n)
    if n % 4 == 0
      emit("cpy_w(#{MEM_ARGS}, #{d}, #{src}, (#{n / 4} as u32));")
    else
      emit("cpy_b(#{MEM_ARGS}, #{d}, #{src}, (#{n} as u32));")
    end
  end

  # ---- expressions

  def rval(x, dty)
    h = head_of(x)
    case h
    when "load", "load.v"
      ty = parse_type(x[1])
      return @locals[x[2].name][0] if x[2].is_a?(IRSym) && x[2].sig == "$" && @locals.key?(x[2].name)
      a, _ = operand(x[2])
      load_expr(a, ty)
    when "bitcast"
      v, vty = operand(x[2])
      raise Refused, "bitcast of a #{vty[0]}" unless vty[0] == "ptr"
      v
    when "offset"
      b, _ = operand(x[1])
      "(#{b} + (#{as_int(x[2]) & 0xffffffff} as u32))"
    when "index"
      b, _ = operand(x[1])
      i, ity = operand(x[2])
      sz = x[3].is_a?(String) && x[3].start_with?("%") ? bits_of(*operand(x[3])) : "(#{as_int(x[3]) & 0xffffffff} as u32)"
      "(#{b} + #{bits_of(i, ity)} * #{sz})"
    when "pdiff"
      a, _ = operand(x[1])
      b, _ = operand(x[2])
      d = "(((#{a} - #{b}) as i32) / (#{as_int(x[3])} as i32))"
      dty[0] == "int" && dty[1] == 8 ? "(#{d} as #{wt(dty)})" : d
    when "wadd", "wsub", "wmul"
      ty = parse_type(x[1])
      a, _ = operand(x[2])
      b, _ = operand(x[3])
      op = { "wadd" => "+", "wsub" => "-", "wmul" => "*" }[h]
      canon("(#{a} #{op} #{b})", ty)
    when "wneg"
      ty = parse_type(x[1])
      a, _ = operand(x[2])
      canon(ty[2] ? "(-#{a})" : "(#{zero_of(ty)} - #{a})", ty)
    when "cdiv", "crem"
      checked_div(h, parse_type(x[1]), x[2], x[3])
    when "cshl", "cshr", "wshl"
      checked_shift(h, parse_type(x[1]), x[2], x[3])
    when "and", "or", "xor"
      ty = parse_type(x[1])
      a, _ = operand(x[2])
      b, _ = operand(x[3])
      if bool_ty?(ty)
        return "(#{a} != #{b})" if h == "xor"
        return "(#{a} #{h == 'and' ? '&&' : '||'} #{b})"
      end
      "(#{a} #{{ 'and' => '&', 'or' => '|', 'xor' => '^' }[h]} #{b})"
    when "not"
      ty = parse_type(x[1])
      a, _ = operand(x[2])
      bool_ty?(ty) ? "(!#{a})" : canon("(~#{a})", ty)
    when "fadd", "fsub", "fmul", "fdiv"
      ty = parse_type(x[1])
      raise Refused, "#{h} on #{ty[0]}" unless ty[0] == "float"
      wt(ty)
      a, _ = operand(x[2])
      b, _ = operand(x[3])
      "(#{a} #{{ 'fadd' => '+', 'fsub' => '-', 'fmul' => '*', 'fdiv' => '/' }[h]} #{b})"
    when "fneg"
      wt(parse_type(x[1]))
      a, _ = operand(x[2])
      "(-#{a})"
    when "iconv"
      ty = parse_type(x[1])
      a, aty = operand(x[2])
      int_convert(ty, a, aty)
    when "p2i"
      ty = parse_type(x[1])
      a, _ = operand(x[2])
      from_bits(a, ty)
    when "i2p"
      a, aty = operand(x[2])
      bits_of(a, aty)
    when "fconv"
      ty = parse_type(x[1])
      a, aty = operand(x[2])
      wt(ty)
      wt(aty)
      a
    when "i2f", "u2f"
      wt(parse_type(x[1]))
      a, aty = operand(x[2])
      # a bool is 1 unsigned, -1 signed (an i1 of all ones)
      return "b2f(#{a}, #{h == 'u2f' ? '1.0' : '-1.0'})" if bool_ty?(aty)
      "(#{a} as f32)"
    when "cf2i"
      ty = parse_type(x[1])
      a, aty = operand(x[2])
      float_to_int(ty, a, aty)
    when "lt", "le", "gt", "ge", "eq", "ne", "lt.s", "le.s", "gt.s", "ge.s", "eq.s", "ne.s",
         "lt.u", "le.u", "gt.u", "ge.u", "eq.u", "ne.u", "lt.f", "le.f", "gt.f", "ge.f", "eq.f", "ne.f"
      op = h.split(".")[0]
      a, _ = operand(x[2])
      b, _ = operand(x[3])
      "(#{a} #{{ 'lt' => '<', 'le' => '<=', 'gt' => '>', 'ge' => '>=', 'eq' => '==', 'ne' => '!=' }[op]} #{b})"
    when "call"
      e = call_expr(x)
      raise Refused, "value of a call of void function" if e.nil?
      e
    when "const"
      ty = parse_type(x[1])
      return float_lit(x[2].to_s) if ty[0] == "float"
      int_lit(ty, as_int(x[2]))
    when "null"
      "(0 as u32)"
    else
      raise Refused, "expression #{h}" if h
      a, _ = operand(x)
      a
    end
  end

  def checked_div(h, ty, xa, xb)
    raise Refused, "#{h} on #{ty[0]}" unless int_ty?(ty)
    a, _ = operand(xa)
    b, _ = operand(xb)
    if ty[2]
      min = int_lit(ty, -(1 << (ty[1] * 8 - 1)))
      bad = "(#{b} == #{int_lit(ty, 0)} || (#{b} == #{int_lit(ty, -1)} && #{a} == #{min}))"
    else
      bad = "(#{b} == #{int_lit(ty, 0)})"
    end
    one = int_lit(ty, 1)
    emit_if("thread", bad)
    @ind += 1
    trap(1)
    @ind -= 1
    emit("}")
    # the division by a zero divisor (or INT_MIN / -1) divides by 1 instead: undefined in SPIR-V, and the flag is set
    canon("(#{a} #{h == 'cdiv' ? '/' : '%'} std::select(#{bad}, #{one}, #{b}))", ty)
  end

  def checked_shift(h, ty, xa, xb)
    raise Refused, "#{h} on #{ty[0]}" unless int_ty?(ty)
    a, _ = operand(xa)
    cnt, cty = operand(xb)
    raise Refused, "shift count of type #{cty[0]}" unless int_ty?(cty)
    width = ty[1] == 8 ? 64 : [ty[1] * 8, 32].min
    cb = bits_of(cnt, cty)
    emit_if("thread", "#{cb} >= (#{width} as u32)")
    @ind += 1
    trap(2)
    @ind -= 1
    emit("}")
    count = "(#{cb} & (#{width == 64 ? 63 : 31} as u32))"
    count = "(#{count} as #{wt(ty)})" unless wt(ty) == "u32"   # Bento shifts by a count of the value's type
    canon("(#{a} #{h == 'cshr' ? '>>' : '<<'} #{count})", ty)
  end

  def int_convert(ty, a, aty)
    return "(#{a} != #{bool_ty?(aty) ? 'false' : zero_of(aty)})" if bool_ty?(ty)
    raise Refused, "iconv to #{ty[0]}" unless ty[0] == "int"
    raise Refused, "iconv of a #{aty[0]}" unless aty[0] == "int" || aty[0] == "ptr"
    src = bool_ty?(aty) ? "(#{a} as u32)" : a
    # Bento's `as` between integers sign-extends a signed source and truncates; a narrow target is canonicalized after
    return "(#{src} as #{wt(ty)})" if ty[1] >= 4
    from_bits("(#{src} as u32)", ty)
  end

  def float_to_int(ty, a, aty)
    raise Refused, "cf2i to #{ty[0]}" unless int_ty?(ty)
    wt(aty)
    bits = ty[1] * 8
    if ty[2]
      lo = -(1 << (bits - 1))
      hi = 1 << (bits - 1)
      lo_op, lo_v = bits <= 24 ? [">", (lo - 1).to_f] : [">=", lo.to_f]
    else
      lo_op, lo_v = ">", -1.0
      hi = 1 << bits
    end
    # the largest float below hi: the clamp's upper bound (hi itself is a power of two, and does not fit)
    top = bits > 24 ? hi - (1 << (bits - 24)) : hi - 1
    emit_if("thread", "!(#{a} #{lo_op} #{float_lit(lo_v.to_s)} && #{a} < #{float_lit(hi.to_f.to_s)})")
    @ind += 1
    trap(6)
    @ind -= 1
    emit("}")
    clamped = "std::clamp(#{a}, #{ty[2] ? float_lit(lo.to_f.to_s) : '0.0'}, #{float_lit(top.to_f.to_s)})"
    return "(#{clamped} as #{wt(ty)})" if ty[1] >= 4
    from_bits(ty[2] ? "((#{clamped} as i32) as u32)" : "(#{clamped} as u32)", ty)
  end

  # ---- calls

  def call_expr(x)
    callee = x[2]
    raise Refused, "indirect call" unless callee.is_a?(IRSym) && callee.sig == "&"
    name = callee.name
    args = x.drop(3)
    return B_SYCL_VALUES[name] if B_SYCL_VALUES.key?(name)
    if BARRIER_NAMES.include?(name)
      emit("barrier();")
      return nil
    end
    if SHUFFLE_NAMES.key?(name)
      need(:shuffle)
      return "#{SHUFFLE_NAMES[name]}(#{MEM_ARGS}, #{args.map { |a| operand(a)[0] }.join(', ')})"
    end
    if name == "__nfcxx_sycl_fence"
      order, scope = args
      raise Refused, "#{name} with a non-literal order or scope" unless head_of(order) == "const" && head_of(scope) == "const"
      # memory_scope: work_item 0, sub_group 1, work_group 2, device 3, system 4. Every order is an acquire-release fence here.
      emit("std::fence(#{as_int(scope[2]) <= 2 ? '.Workgroup' : '.Dispatch'}, FENCE);")
      return nil
    end
    if name == "__nfcxx_sycl_fn1" || name == "__nfcxx_sycl_fn2" || name == "__nfcxx_sycl_fn3"
      op = args[0]
      raise Refused, "#{name} with a non-constant operation" unless head_of(op) == "const"
      tpl = B_SYCL_MATH[as_int(op[2])]
      raise Refused, "#{name} operation #{as_int(op[2])}" if tpl.nil?
      return subst_math(tpl, args.drop(1).map { |a| operand(a)[0] })
    end
    if name.start_with?("__nfcxx_sycl_atomic_")
      kind = name[20..-1]
      raise Refused, "intrinsic #{name}" unless SYCL_ATOMICS.include?(kind)
      need(:"atomic_#{kind}")
      return "at_#{kind}(#{MEM_ARGS}, #{args.map { |a| operand(a)[0] }.join(', ')})"
    end
    if name == "__nfcxx_sycl_dp4a"
      a, b, cc = args.map { |e| operand(e)[0] }
      byte = ->(v, k) { "(((#{v} << #{24 - 8 * k}) as i32) >> 24)" }
      prods = (0...4).map { |k| "#{byte.call("(#{a} as u32)", k)} * #{byte.call("(#{b} as u32)", k)}" }
      return "(#{prods.join(' + ')} + #{cc})"
    end
    raise Refused, "unknown device intrinsic #{name}" if name.start_with?("__nfcxx_") && !B_LIBM_F32.key?(name)
    return subst_math(B_LIBM_F32[name], args.map { |a| operand(a)[0] }) if B_LIBM_F32.key?(name)
    return "std::abs(#{operand(args[0])[0]})" if (name == "abs" || name == "labs" || name == "llabs") && args.length == 1
    if %w[memcpy memmove __builtin_memcpy __builtin_memmove].include?(name) && args.length == 3 && head_of(args[2]) == "const"
      d = operand(args[0])[0]
      copy_stmt(d, operand(args[1])[0], as_int(args[2][2]))
      return d
    end
    if %w[memset __builtin_memset].include?(name) && args.length == 3 && head_of(args[1]) == "const" && head_of(args[2]) == "const"
      d = operand(args[0])[0]
      emit("fill_b(#{MEM_ARGS}, #{d}, (#{as_int(args[1][2]) & 255} as u32), (#{as_int(args[2][2])} as u32));")
      return d
    end
    callee_fn = @mod.fns[name]
    raise Refused, "call of #{name}, which has no body in the device unit (a host function, or a declaration)" if callee_fn.nil?
    raise Refused, "call of #{name} with #{args.length} arguments, it takes #{callee_fn.ptypes.length}" if args.length != callee_fn.ptypes.length
    xs = [MEM_ARGS] + args.map { |a| operand(a)[0] }
    "#{callee_fn.wname}(#{xs.join(', ')})"
  end

  # ---- statements

  # a flag that carries a jump out of nested constructs (see close_frame)
  def flag_for(frame)
    if frame[:flag].nil?
      @nflag += 1
      frame[:flag] = "g#{@nflag}"
      @decls[frame[:flag]] = "u32"
    end
    frame[:flag]
  end

  def open_frame(kind, brk, cont, q = "thread")
    f = super(kind, brk, cont)
    f[:q] = q
    f
  end

  # After the closing brace of construct f: a jump that left it from inside a nested construct set the target's flag.
  # A switch is a one-pass loop here, so a continue of a loop outside it is carried the same way.
  def close_frame(f)
    @ctx.pop
    f[:pending].each_key do |target|
      flag = target[:flag]
      emit_if(target[:q], "#{flag} != (0 as u32)")
      @ind += 1
      parent = @ctx[-1]
      if parent.equal?(target)
        if target[:kind] == :loop
          emit_if(target[:q], "#{flag} == (1 as u32)")
          emit("  #{flag} = (0 as u32);")
          emit("  break;")
          emit("}")
          emit("#{flag} = (0 as u32);")
          emit("continue;")
        else
          emit("#{flag} = (0 as u32);")
          emit("break;")
        end
      else
        raise Refused, "goto leaves its construct" if parent.nil?
        emit("break;")
        parent[:pending][target] = true
      end
      @ind -= 1
      emit("}")
    end
  end

  def jump_to(frame, kind)
    idx = @ctx.index { |cf| cf.equal?(frame) }
    raise Refused, "jump from outside its construct" if idx.nil?
    between = @ctx[(idx + 1)..-1]
    if between.empty?
      emit(kind == :brk ? "break;" : "continue;")
    else
      emit("#{flag_for(frame)} = (#{kind == :brk ? 1 : 2} as u32);")
      emit("break;")
      @ctx[-1][:pending][frame] = true
    end
  end

  def goto_stmt(name)
    ent = @labels[name]
    raise Refused, "goto \"#{name}\" (not the end of a loop body or the label after a loop or switch)" if ent.nil?
    jump_to(ent[0], ent[1])
  end

  def stmt(s)
    h = head_of(s)
    case h
    when "block"
      stmts(s.drop(1))
    when "let"
      ty = parse_type(s[2])
      e = rval(s[3], ty)
      v = set_reg(s[1], ty)
      emit("#{v} = #{e};")
    when "set"
      r = @regs[s[1]]
      raise BadIR, "set of #{s[1]} before its let" if r.nil?
      v, _ = operand(s[2])
      emit("#{r[0]} = #{v};")
    when "store", "store.v"
      ty = parse_type(s[1])
      v, _ = operand(s[3])
      if s[2].is_a?(IRSym) && s[2].sig == "$" && @locals.key?(s[2].name)
        emit("#{@locals[s[2].name][0]} = #{v};")
      else
        a, _ = operand(s[2])
        store_stmt(a, ty, v)
      end
    when "if"
      c, cty = operand(s[1])
      raise BadIR, "if condition is not a bool" unless bool_ty?(cty)
      then_f = s.drop(2).find { |f| head_of(f) == "then" }
      else_f = s.drop(2).find { |f| head_of(f) == "else" }
      raise BadIR, "if without then" if then_f.nil?
      emit_if(qual(s), c)
      @ind += 1
      stmts(then_f.drop(1))
      @ind -= 1
      if else_f && else_f.length > 1
        emit("} else {")
        @ind += 1
        stmts(else_f.drop(1))
        @ind -= 1
      end
      emit("}")
    when "loop"
      body_f = s.drop(1).find { |f| head_of(f) == "body" }
      step_f = s.drop(1).find { |f| head_of(f) == "step" }
      raise BadIR, "loop without body and step" if body_f.nil? || step_f.nil?
      brk = @pending_brk
      @pending_brk = nil
      q = qual(s)
      frame = open_frame(:loop, brk, tail_label(body_f.drop(1)), q)
      # the step runs at the top of every iteration but the first, so that a continue (to the top) runs it
      first = nil
      if step_f.length > 1
        @nflag += 1
        first = "lf#{@nflag}"
        @decls[first] = "b32"
        emit("#{first} = false;")
      end
      emit("#{q} for {")
      @ind += 1
      if first
        emit_if(q, first)
        @ind += 1
        stmts(step_f.drop(1))
        @ind -= 1
        emit("}")
        emit("#{first} = true;")
      end
      stmts(body_f.drop(1))
      @ind -= 1
      emit("}")
      close_frame(frame)
    when "switch"
      switch_stmt(s)
    when "break"
      f = @ctx[-1]
      raise BadIR, "break outside a loop or switch" if f.nil?
      emit("break;")
    when "continue"
      f = @ctx.reverse.find { |cf| cf[:kind] == :loop }
      raise BadIR, "continue outside a loop" if f.nil?
      jump_to(f, :cont)
    when "goto"
      goto_stmt(s[1].to_s)
    when "label"
      raise Refused, "label \"#{s[1]}\" (not the end of a loop body or the label after a loop or switch)" unless @labels.key?(s[1].to_s)
    when "trap", "unreachable"
      trap(5)
    when "bounds"
      v, vty = operand(s[1])
      n = s[2].is_a?(String) && s[2].start_with?("%") ? bits_of(*operand(s[2])) : "(#{as_int(s[2])} as u32)"
      emit_if("thread", "#{bits_of(v, vty)} >= #{n}")
      @ind += 1
      trap(3)
      @ind -= 1
      emit("}")
    when "nonnull"
      unless s[1].is_a?(IRSym) && s[1].sig == "&"
        p, _ = operand(s[1])
        emit_if("thread", "#{p} == (0 as u32)")
        @ind += 1
        trap(4)
        @ind -= 1
        emit("}")
      end
    when "return"
      if @ret.nil?
        emit("return;")
      else
        v, _ = operand(s[1])
        emit("return #{v};")
      end
    when "eval"
      raise Refused, "eval of #{form_text(s[1])}" unless s.length == 2 && head_of(s[1]) == "call"
      e = call_expr(s[1])
      emit("#{e};") if e && !B_SYCL_VALUES.key?(s[1][2].name)
    when "copy"
      d, _ = operand(s[2])
      src, _ = operand(s[3])
      copy_stmt(d, src, as_int(s[1]))
    else
      raise Refused, "statement #{h || form_text(s)}"
    end
  end

  # A switch is a one-pass loop: one `if` per arm (the arms do not fall through: each ends with a jump), the default arm last,
  # then a break. A break in an arm leaves the loop; a continue of the enclosing loop goes through a flag (close_frame).
  def switch_stmt(s)
    brk = @pending_brk
    @pending_brk = nil
    body_f = s.drop(1).find { |f| head_of(f) == "body" }
    raise BadIR, "switch without body" if body_f.nil?
    v, vty = operand(s[1])
    raise Refused, "switch on a #{vty[0]}" unless int_ty?(vty)
    items = []
    expand = lambda { |f| head_of(f) == "block" ? f.drop(1).each { |t| expand.call(t) } : items << f }
    body_f.drop(1).each { |f| expand.call(f) }
    arms = []
    cur = nil
    items.each do |it|
      h = head_of(it)
      if h == "case" || h == "default"
        if cur.nil? || !cur[1].empty?
          cur = [[], []]
          arms << cur
        end
        cur[0] << (h == "case" ? int_lit(vty, as_int(it[1][2])) : "default")
      else
        raise Refused, "statement before the first case of a switch" if cur.nil?
        cur[1] << it
      end
    end
    arms.each_with_index do |arm, i|
      next if i == arms.length - 1 || arm[1].empty?
      raise Refused, "switch arm falls through into the next one" unless jump?(arm[1][-1])
    end
    q = qual(s)
    @nflag += 1
    sel = "sw#{@nflag}"
    @decls[sel] = wt(vty)
    emit("#{sel} = #{v};")
    frame = open_frame(:switch, brk, nil, q)
    emit("#{q} for {")
    @ind += 1
    dflt = nil
    arms.each do |arm|
      labels = arm[0].reject { |l| l == "default" }
      if arm[0].include?("default")
        dflt = arm
        next
      end
      emit_if(qual(arm[1]), labels.map { |l| "#{sel} == #{l}" }.join(" || "))
      @ind += 1
      stmts(arm[1])
      emit("break;") unless arm[1].length > 0 && jump?(arm[1][-1])
      @ind -= 1
      emit("}")
    end
    stmts(dflt[1]) if dflt
    emit("break;")
    @ind -= 1
    emit("}")
    close_frame(frame)
  end

  # ---- the function text

  def text
    ps = [MEM_PARAMS]
    @ptypes.each_with_index { |t, k| ps << "p#{k}: #{wt(t)}" }
    out = []
    out << "// #{@name}"
    out << "fn #{@wname}(#{ps.join(', ')})#{@ret ? ' -> ' + wt(@ret) : ''} {"
    @decls.each { |v, t| out << "\t#{decl_text(v, t)}" }
    out.concat(@lines.map { |l| l.sub(/\A(  )+/) { |m| "\t" * (m.length / 2) } })
    last = @lines.reverse.find { |l| !l.strip.empty? }
    out << "\treturn #{zero_of(@ret)};" if @ret && !(last && last.start_with?("  return"))
    out << "}"
    out.join("\n") + "\n"
  end
end

# ------------------------------------------------------------------ the module

B_PRELUDE = <<'BENTO'
import std;

const WGX: u32 = @WGX@;
const WGY: u32 = @WGY@;
const WGZ: u32 = @WGZ@;
const WG_WORDS: u32 = @WG_WORDS@;
const WG_ITEMS: u32 = @WGX@ * @WGY@ * @WGZ@;
const SH_WORDS: u32 = @SH_WORDS@;   // the shuffle area: one word per work-item when a kernel shuffles, else 0
const WGS_WORDS: u32 = @WGS_WORDS@;   // the kernel's work-group statics (BMod#wgs; the runtime fills it per kernel)
const WG_ALL: u32 = @WG_WORDS@ + 256 + SH_WORDS + WGS_WORDS;
const STATIC_BASE: u32 = @STATIC_BASE@;
const HEAP_BASE: u32 = 0x10000000;
const STK_WORDS: u32 = @STK_WORDS@;
const FENCE: u32 = std::ACQUIRE_RELEASE | std::WORKGROUP_MEMORY | std::STORAGE_MEMORY;

struct Data {
	[[storage(0)]]    heap:  [array; _]u32,
	[[storage(1)]]    clos:  [array; _]u32,
	[[immediate(0)]]  gsize: u32x4,
	[[immediate(16)]] goff:  u32x4,   // w: the high word of the USM arena's host address
}

fn barrier() {
	std::barrier(.Workgroup, .Workgroup, FENCE);
}

fn hix(p: u32) -> u32 { return (p - HEAP_BASE) >> 2; }
fn lix(p: u32) -> u32 { return (p & 0x3fffffff) >> 2; }

fn b2f(b: b32, one: f32) -> f32 {
	let r = 0.0;
	thread if b { r = one; }
	return r;
}

// erf, expm1 and log1p (math ops 21-23; std:: has none). erf: Abramowitz and Stegun 7.1.26 (absolute error below 1.5e-7);
// expm1 and log1p: the exp and log of the rounded argument, corrected by the rounding (Goldberg's / Kahan's forms).
fn m_erf(x: f32) -> f32 {
	let a = std::abs(x);
	let t = 1.0 / (1.0 + 0.3275911 * a);
	let p = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
	let r = 1.0 - p * std::exp(-a * a);
	thread if x < 0.0 { r = -r; }
	return r;
}

fn m_expm1(x: f32) -> f32 {
	let u = std::exp(x);
	let r = (u - 1.0) * x / std::log(u);
	thread if u == 1.0 { r = x; }
	thread if u - 1.0 == -1.0 { r = -1.0; }
	thread if x > 88.0 { r = u; }
	return r;
}

fn m_log1p(x: f32) -> f32 {
	let u = 1.0 + x;
	let r = std::log(u) * x / (u - 1.0);
	thread if u == 1.0 { r = x; }
	thread if u == 0.0 || x > 1.0e30 { r = std::log(u); }
	return r;
}

fn trap(MEM, code: u32) {
	std::atomic_max(&h[1], code, .Dispatch, 0);
}

// Every index is clamped to its array: the optimizer may flatten the branches into selects and load from all four memories
// (lavapipe crashed reading the 4 KB closure buffer at a heap address's index). s[15] is the heap's last word.
fn ld32(MEM, p: u32) -> u32 {
	let sp = p >> 30;
	thread if sp == 3 { return c[std::min(lix(p), 1023)]; }
	thread if sp == 2 { return s[std::min(lix(p), STK_WORDS - 1)]; }
	thread if sp == 1 { return w[std::min(lix(p), WG_ALL - 1)]; }
	return h[std::min(hix(p), s[15])];
}

fn st32(MEM, p: u32, v: u32) {
	let sp = p >> 30;
	thread if sp == 3 { trap(h, c, w, s, 7); return; }
	thread if sp == 2 { s[std::min(lix(p), STK_WORDS - 1)] = v; return; }
	thread if sp == 1 { w[std::min(lix(p), WG_ALL - 1)] = v; return; }
	h[std::min(hix(p), s[15])] = v;
}

fn ptr_hi(MEM, p: u32) -> u32 {
	thread if p != 0 && (p >> 30) == 0 { return s[12]; }
	return 0;
}

// the word v of lane src of the caller's sub-group (a block of s[13] consecutive local ids; s[14] is the local linear id),
// through the shuffle area of work-group memory. A lane past the end of the work-group gives the caller's own word.
fn sg_shuffle(MEM, v: u32, src: u32) -> u32 {
	let lin = s[14];
	let base = WG_WORDS + 256;
	barrier();
	w[base + lin] = v;
	barrier();
	let from = (lin & ~(s[13] - 1)) + src;
	let r = v;
	thread if from < WG_ITEMS { r = w[std::min(base + from, WG_ALL - 1)]; }
	return r;
}
fn sg_shuffle_xor(MEM, v: u32, mask: u32) -> u32 {
	return sg_shuffle(h, c, w, s, v, (s[14] & (s[13] - 1)) ^ mask);
}

fn ld8(MEM, p: u32) -> u32 { return (ld32(h, c, w, s, p & 0xfffffffc) >> ((p & 3) * 8)) & 0xff; }
fn ld16(MEM, p: u32) -> u32 { return (ld32(h, c, w, s, p & 0xfffffffc) >> ((p & 2) * 8)) & 0xffff; }

// a store of 1 or 2 bytes: an atomic and/or pair on the word in shared memory, as its neighbours may be written at once
fn stsub(MEM, p: u32, v: u32, mask: u32, sh: u32) {
	let sp = p >> 30;
	let m = ~(mask << sh);
	let x = (v & mask) << sh;
	thread if sp == 3 { trap(h, c, w, s, 7); return; }
	thread if sp == 2 { let i = std::min(lix(p), STK_WORDS - 1); s[i] = (s[i] & m) | x; return; }
	thread if sp == 1 {
		std::atomic_and(&w[std::min(lix(p), WG_ALL - 1)], m, .Workgroup, 0);
		std::atomic_or(&w[std::min(lix(p), WG_ALL - 1)], x, .Workgroup, 0);
		return;
	}
	std::atomic_and(&h[std::min(hix(p), s[15])], m, .Dispatch, 0);
	std::atomic_or(&h[std::min(hix(p), s[15])], x, .Dispatch, 0);
}
fn st8(MEM, p: u32, v: u32) { stsub(h, c, w, s, p, v, 0xff, (p & 3) * 8); }
fn st16(MEM, p: u32, v: u32) { stsub(h, c, w, s, p, v, 0xffff, (p & 2) * 8); }

fn cpy_w(MEM, d: u32, src: u32, n: u32) {
	thread for let i: u32 = 0; i < n; i += 1 { st32(h, c, w, s, d + i * 4, ld32(h, c, w, s, src + i * 4)); }
}
fn cpy_b(MEM, d: u32, src: u32, n: u32) {
	thread for let i: u32 = 0; i < n; i += 1 { st8(h, c, w, s, d + i, ld8(h, c, w, s, src + i)); }
}
fn fill_b(MEM, d: u32, v: u32, n: u32) {
	thread for let i: u32 = 0; i < n; i += 1 { st8(h, c, w, s, d + i, v); }
}
BENTO

# Atomics (sycl.hpp's __nfcxx_sycl_atomic_*): on work-group memory or the heap. Bento's own operations where the word is
# a u32, a compare-and-swap loop for signed min and max and for floats.
B_ATOMIC_NATIVE = { "add" => "atomic_add", "and" => "atomic_and", "or" => "atomic_or", "xor" => "atomic_xor",
                    "xchg" => "atomic_exchange", "umax" => "atomic_max", "umin" => "atomic_min" }

def b_atomic_helper(kind)
  mems = [["w", "WIX", ".Workgroup"], ["h", "HIX", ".Dispatch"]]
  out = +""
  if kind == "load"
    out << "fn at_load(MEM, p: u32) -> i32 {\n"
    out << "\tthread if (p >> 30) == 1 { return std::atomic_load(&w[WIX], .Workgroup, 0) as i32; }\n"
    out << "\treturn std::atomic_load(&h[HIX], .Dispatch, 0) as i32;\n}\n"
  elsif B_ATOMIC_NATIVE.key?(kind)
    op = B_ATOMIC_NATIVE[kind]
    out << "fn at_#{kind}(MEM, p: u32, v: i32) -> i32 {\n"
    out << "\tthread if (p >> 30) == 1 { return std::#{op}(&w[WIX], v as u32, .Workgroup, 0) as i32; }\n"
    out << "\treturn std::#{op}(&h[HIX], v as u32, .Dispatch, 0) as i32;\n}\n"
  elsif kind == "cas"
    out << "fn at_cas(MEM, p: u32, e: i32, d: i32) -> i32 {\n"
    out << "\tthread if (p >> 30) == 1 { return std::atomic_compare_exchange(&w[WIX], e as u32, d as u32, .Workgroup, 0) as i32; }\n"
    out << "\treturn std::atomic_compare_exchange(&h[HIX], e as u32, d as u32, .Dispatch, 0) as i32;\n}\n"
  else
    float = kind.start_with?("f")
    vt = float ? "f32" : "i32"
    nv = case kind
         when "max" then "std::select((old as i32) > v, old, v as u32)"
         when "min" then "std::select((old as i32) < v, old, v as u32)"
         when "fadd" then "std::float_bits_to_uint(std::uint_bits_to_float(old) + v)"
         when "fmin" then "std::float_bits_to_uint(std::min(std::uint_bits_to_float(old), v))"
         when "fmax" then "std::float_bits_to_uint(std::max(std::uint_bits_to_float(old), v))"
         else raise Refused, "atomic #{kind}"
         end
    back = float ? "std::uint_bits_to_float(old)" : "old as i32"
    out << "fn at_#{kind}(MEM, p: u32, v: #{vt}) -> #{vt} {\n"
    mems.each_with_index do |(m, ix, scope), k|
      out << (k == 0 ? "\tthread if (p >> 30) == 1 {\n" : "\t{\n")
      out << "\t\tlet i = #{ix};\n\t\tlet old = std::atomic_load(&#{m}[i], #{scope}, 0);\n"
      out << "\t\tthread for {\n\t\t\tlet r = std::atomic_compare_exchange(&#{m}[i], old, #{nv}, #{scope}, 0);\n"
      out << "\t\t\tthread if r == old { break; }\n\t\t\told = r;\n\t\t}\n\t\treturn #{back};\n\t}\n"
    end
    out << "}\n"
  end
  # every index clamped to its array, as in ld32: the optimizer may evaluate both memories' accesses (lavapipe without SSE
  # crashed reading work-group memory at a heap address's index, atomics.cpp and redcustom.cpp in CI)
  out.gsub("WIX", "std::min(lix(p), WG_ALL - 1)").gsub("HIX", "std::min(hix(p), s[15])")
end

# (Copied from scripts/pathb-spirv-emit.rb, which does the same for the SPIR-V path.)
# The front end default-initialises an array of a class with a non-trivial constructor by one runtime helper call,
# __cxa_vec_ctor(array, count, size, constructor address, null). The device pass has no runtime helper and no constructor
# address, so the call is unrolled here into one direct call of the constructor per element (the element address is the
# array plus i * size). The let that holds the constructor's address is dropped when that address was used only by these
# calls. Any other use of the address stays and is refused as before.
def cxa_count(x, name)
  return (x == name ? 1 : 0) if x.is_a?(String)
  return 0 unless x.is_a?(Array)
  x.inject(0) { |a, y| a + cxa_count(y, name) }
end

def cxa_ctor_refs(x, name)
  return 0 unless x.is_a?(Array)
  n = 0
  if head_of(x) == "call" && x[2].is_a?(IRSym) && x[2].name == "__cxa_vec_ctor" && x[6] == name
    n += 1
  end
  x.each { |y| n += cxa_ctor_refs(y, name) }
  n
end

def cxa_resolve(a, regs)
  return a.name if a.is_a?(IRSym) && a.sig == "&"
  return regs[a] if a.is_a?(String) && regs.key?(a)
  nil
end

def expand_cxa_vec_ctor(body)
  counter = [0]
  expand = lambda do |x, regs|
    out = []
    x.each do |c|
      if head_of(c) == "let" && c.length == 4 && c[3].is_a?(Array) && head_of(c[3]) == "bitcast" &&
         c[3][2].is_a?(IRSym) && c[3][2].sig == "&"
        regs[c[1]] = c[3][2].name
        # dropped when its address is used only as a constructor argument
        next if cxa_count(body, c[1]) == 1 + cxa_ctor_refs(body, c[1])
        out << c
        next
      end
      if head_of(c) == "eval" && c[1].is_a?(Array) && head_of(c[1]) == "call" && c[1][2].is_a?(IRSym) &&
         c[1][2].sig == "&" && c[1][2].name == "__cxa_vec_ctor"
        call = c[1]
        ctor = cxa_resolve(call[6], regs)
        raise Refused, "__cxa_vec_ctor with an unknown constructor" if ctor.nil?
        raise Refused, "__cxa_vec_ctor with a destructor" unless head_of(call[7]) == "null"
        raise Refused, "__cxa_vec_ctor with a non-constant count" unless head_of(call[4]) == "const" && call[3].is_a?(String)
        n = as_int(call[4][2])
        size = call[5][2]
        n.times do |i|
          counter[0] += 1
          r = "%cxa#{counter[0]}"
          out << ["let", r, ["ptr", "void"], ["index", call[3], ["const", "unsigned_long", i.to_s], size]]
          out << ["eval", ["call", "void", IRSym.new("&", ctor), r]]
        end
        next
      end
      expand.call(c, regs) if c.is_a?(Array)
      out << c
    end
    x.replace(out)
  end
  expand.call(body, {})
end

def emit_bento_module(src)
  forms = strip_eh_tables(parse_forms(tokenize(strip_comments(src))))
  mod = BMod.new
  sizes = {}
  kernel_sg = {}   # function name => the sub-group size its [[sycl::reqd_sub_group_size(N)]] asks for
  forms.each do |f|
    h = head_of(f)
    if h == "function" then mod.defs[f[1].to_s] = f
    elsif h == "abi-type"
      sizes[f[1].to_s] = as_int(f[2])
      mod.empty_types[f[1].to_s] = true if head_of(f[4]) == "empty"
    elsif h == "global" then mod.globals[f[1].to_s] = f
    elsif h == "data" then mod.datas[f[1].to_s] = f
    elsif h == "sycl-kernel-attr"
      f.drop(2).each { |a| kernel_sg[f[1].to_s] = as_int(a[1]) if head_of(a) == "reqd-sub-group-size" }
    end
  end
  entries = mod.defs.keys.select { |n| n.include?("__nfcxx_sycl_entry_") }
  return ["// no SYCL kernel in this program\n", []] if entries.empty?
  order = []
  state = {}
  visit = lambda do |name|
    next if state[name] == :done
    raise Refused, "recursive call of #{name}" if state[name] == :open
    state[name] = :open
    expand_cxa_vec_ctor(mod.defs[name]) if mod.defs[name].is_a?(Array)   # before its callees are taken
    collect_calls(mod.defs[name], []).select { |c| mod.defs.key?(c) }.uniq.each { |c| visit.call(c) }
    state[name] = :done
    order << name
  end
  entries.each { |e| visit.call(e) }
  # order is callees first here: the uniformity of a callee is known before its callers look at it
  order.each_with_index { |n, i| mod.fns[n] = BFn.new(mod.defs[n], "F#{order.length - i}", mod) }
  order.each { |n| f = mod.fns[n]; f.uniform = f.body_uniform? }
  callers_first = order.reverse
  callers_first.each do |n|
    f = mod.fns[n]
    f.callees.each do |c|
      cf = mod.fns[c]
      cf.base = f.base + f.frame if f.base + f.frame > cf.base
    end
  end
  stk_bytes = STACK_HEADER
  order.each { |n| f = mod.fns[n]; stk_bytes = STACK_HEADER + f.base + f.frame if STACK_HEADER + f.base + f.frame > stk_bytes }
  # the functions each kernel reaches: its sub-group size and its work-group statics
  reach = lambda do |e|
    seen = { e => true }
    todo = [e]
    until todo.empty?
      collect_calls(mod.defs[todo.pop], []).each { |c| todo << c if mod.defs.key?(c) && !seen[c] && (seen[c] = true) }
    end
    seen.keys
  end
  mod.wgs_groups = entries.map { |e| reach.call(e) }
  callers_first.each { |n| mod.fns[n].compile }

  # each kernel's sub-group size: 16, or what a function it reaches asks for

  sg_sizes = entries.map do |e|
    asked = reach.call(e).map { |n| kernel_sg[n] }.compact.uniq
    raise Refused, "kernel #{e}: its functions ask for different sub-group sizes (#{asked.join(', ')})" if asked.length > 1
    asked.first || SUBGROUP_SIZE
  end

  manifest = []
  eps = []
  entries.each_with_index do |e, k|
    f = mod.fns[e]
    raise Refused, "kernel #{e} takes parameters" unless f.ptypes.empty?
    key, struct = kernel_key(mod.defs[e])
    raise Refused, "kernel #{e}: cannot find the closure type (no cast of __nfcxx_sycl_closure())" if key.nil?
    manifest << "k#{k}\t#{key}\t#{sizes[struct] || 0}\t#{mod.wgs_words(mod.wgs_groups[k])}"
    eps << <<~BENTO
      [[stage(.Compute), workgroup_size(@WGX@, @WGY@, @WGZ@)]]
      fn k#{k}(cs: Data) with (t: std::Dispatch, group: std::WorkGroup) {
      	let wgm: workgroup [array; WG_ALL]u32;
      	let stk: [array; STK_WORDS]u32;
      	let wid = group.id + cs.goff.xyz;
      	let lid = group.thread.id;
      	let gid = wid * u32x3 { WGX, WGY, WGZ } + lid;
      	stk[0] = gid.x;
      	stk[1] = gid.y;
      	stk[2] = gid.z;
      	stk[3] = lid.x;
      	stk[4] = lid.y;
      	stk[5] = lid.z;
      	stk[6] = wid.x;
      	stk[7] = wid.y;
      	stk[8] = wid.z;
      	stk[9] = cs.gsize.x;
      	stk[10] = cs.gsize.y;
      	stk[11] = cs.gsize.z;
      	stk[12] = cs.goff.w;
      	stk[13] = #{sg_sizes[k]};
      	stk[14] = group.thread.index;
      	stk[15] = cs.gsize.w;
      	#{f.wname}(&cs.heap, &cs.clos, &wgm, &stk);
      }
    BENTO
  end
  if mod.static_size > 0
    bytes, relocs = mod.static_image
    manifest << "S\t#{mod.static_size}\t#{bytes.map { |b| ('0' + b.to_s(16))[-2, 2] }.join}"
    relocs.each { |o, t| manifest << "R\t#{o}\t#{t}" }
  end
  out = +"// Generated by scripts/pathb-bento-emit.rb from the Path B IR; do not edit. A template: see the header of that script.\n"
  out << B_PRELUDE.gsub("MEM,", MEM_PARAMS + ",").sub("@STK_WORDS@", ((stk_bytes + 3) / 4).to_s)
                  .sub("@SH_WORDS@", mod.need[:shuffle] ? "WG_ITEMS" : "0")
  SYCL_ATOMICS.each { |k| out << b_atomic_helper(k).gsub("MEM,", MEM_PARAMS + ",") if mod.need[:"atomic_#{k}"] }
  out << "\n"
  callers_first.reverse.each { |n| out << mod.fns[n].text << "\n" }
  eps.each { |e| out << e << "\n" }
  [out, manifest]
end

def bento_main(argv)
  args = argv.dup
  manifest_path = nil
  while args.length > 0 && args[0].start_with?("--")
    opt = args.shift
    if opt.start_with?("--manifest=")
      manifest_path = opt[11..-1]
    else
      $stderr.write("usage: pathb-bento-emit.rb [--manifest=FILE] [FILE.ir | -] > out.bento\n")
      return 1
    end
  end
  src = (args.empty? || args[0] == "-") ? $stdin.read : read_input(args[0])
  begin
    text, manifest = emit_bento_module(src)
  rescue Refused => e
    $stderr.write("refused: #{e.message}\n")
    return 3
  rescue BadIR => e
    $stderr.write("error: #{e.message}\n")
    return 1
  end
  $stdout.write(text)
  File.open(manifest_path, "wb") { |f| f.write(manifest.join("\n") + "\n") } if manifest_path
  0
end

rc = bento_main(ARGV)
exit(rc) if rc != 0
