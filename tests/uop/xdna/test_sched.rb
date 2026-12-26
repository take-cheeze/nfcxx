#!/usr/bin/env ruby
# frozen_string_literal: true

# The scheduler of the AIE2P core (scripts/uopgen/targets/xdna_sched.rb) and the element-wise kernels made with it
# (xdna_map_asm.rb): schedules replayed against their program, broken ones noticed, the operations run on numbers against
# xdna_map.rb's interpreter, and the final words against the timing model.
require_relative "../../../scripts/uopgen/targets/xdna_map_asm"

S = XdnaSched
A = UopGen::XdnaMapAsm
M = UopGen::XdnaMap
$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

def raises(kind, msg)
  yield
  check(false, msg)
rescue kind
  check(true, msg)
end

# 1. Small regions
r = S::Region.new(dm: 0..1, x: 0..1, r: 0..3)
a, b, c = r.reg(:dm), r.reg(:dm), r.reg(:dm)
%i[ll lh hl hh].each_with_index { |p, i| r.op "vlda #{a[p]}, [p0, ##{64 * i}]", mem: [:a, 64 * i, 64] }
r.op "vadd.f #{b}, #{a}, #{a}, r25"
r.op "vadd.f #{c}, #{b}, #{a}, r25"
r.op "vst #{c[:ll]}, [p0, #0]", mem: [:a, 0, 64]
s = r.schedule
check(s.check.empty?, "a small region: #{s.check}")
check(r.bound[:chain] == 14 && s.length == 17, "the longest chain, and the other three loads before it (#{s.length})")
check(s.num[a.id] != s.num[b.id], "a and b live at once; c goes over one of them")
check(s.words == r.schedule.words, "the same schedule every time")
raises(S::Error, "a value that nothing wrote") { S::Region.new(dm: 0..1).tap { |q| q.op "vadd.f #{q.reg(:dm)}, #{q.reg(:dm)}, dm4, r25" }.schedule }
raises(S::Error, "memory without its name") { S::Region.new(dm: 0..1).op "vlda bmll0, [p0, #0]" }
raises(S::Error, "a second write") { S::Region.new(r: 0..3).tap { |q| v = q.reg(:r); 2.times { |i| q.op "movx #{v}, ##{i}" } }.schedule }
q = S::Region.new(x: 0..1, r: 0..3)
xs = 3.times.map { |i| q.reg(:x).tap { |v| q.op "vldb #{v}, [p0, ##{64 * i}]", mem: [:a, 64 * i, 64] } }
q.op "vsel.32 x2, #{xs[0]}, #{xs[1]}, r16"
q.op "vsel.32 x3, #{xs[2]}, #{xs[0]}, r16"
q.op "vsel.32 x4, #{xs[2]}, #{xs[1]}, r16"
raises(S::Error, "three values in two registers") { q.schedule(tries: 8) }

# 2. The operations of a kernel on numbers: 64 lanes, in program order (the replay says that the schedule is the same)
class Machine
  def initialize(a, b)
    @reg = {}
    @mem = Hash.new { |h, k| h[k] = {} } # name -> byte offset -> 32 bits
    { a: a, b: b }.each { |n, v| v.each_with_index { |f, i| @mem[n][4 * i] = bits(f) } }
    @out = {}
  end
  attr_reader :out

  def bits(f) = [f].pack("e").unpack1("V")
  def num(u) = [u & 0xFFFFFFFF].pack("V").unpack1("e")
  def int(u) = [u & 0xFFFFFFFF].pack("V").unpack1("l<")
  def half(u) = M.bf16(num(u)).then { |f| bits(f) >> 16 }

  WHOLE = { "dm" => { nil => 0..3, "l" => 0..1, "h" => 2..3, "ll" => 0..0, "lh" => 1..1, "hl" => 2..2, "hh" => 3..3 },
            "y" => { nil => 0..1, "x0" => 0..0, "x1" => 1..1 }, "x" => { nil => 0..0 }, "l" => { "lo" => 0..0, "hi" => 1..1 }, "r" => { nil => 0..0 } }.freeze
  FIXED = { "y5" => [[0x3F803F80] * 16] * 2, "r26" => [0], "r27" => [0xFFFFFFF0], "r24" => [0x33C], "r25" => [0x3C], "s2" => [23], "s3" => [0] }.freeze

  def get(t)
    return FIXED.fetch(t) unless t =~ S::TOKEN
    WHOLE[$1][$3].map { |i| @reg.fetch([$2.to_i, i]) }
  end

  def set(t, vs)
    raise t unless t =~ S::TOKEN
    ix = WHOLE[$1][$3].to_a
    raise "#{t}: #{vs.size} parts" unless ix.size == vs.size
    ix.zip(vs) { |i, v| @reg[[$2.to_i, i]] = v }
  end

  def lanes(vs) = vs.flatten(1).then { |l| l[0].is_a?(Array) ? l.flatten : l }
  def halves(vs) = lanes(vs).flat_map { |u| [u & 0xFFFF, u >> 16] }
  def four(l) = l.each_slice(16).to_a

  def run(node)
    mn, rest = node.forms[0].text.split(" ", 2)
    o = rest.sub(/\[.*\]/, "[]").split(/,\s*/)
    case mn
    when /\Av?ld[ab]\z/ then set(o[0], [16.times.map { |i| @mem[node.mem[0]].fetch(node.mem[1] + 4 * i) }])
    when "vst" then get(o[0])[0].each_with_index { |u, i| @mem[node.mem[0]][node.mem[1] + 4 * i] = u }
    when "st" then @mem[node.mem[0]][node.mem[1]] = get(o[0])[0]
    when "vst.conv.bf16.fp32" then lanes(get(o[0])).each_with_index { |u, i| @out[rest[/#(\d+)/, 1].to_i / 2 + i] = half(u) }
    when "vconv.bf16.fp32" then set(o[0], [lanes(get(o[1])).map { |u| half(u) }.each_slice(2).map { |p, q| p | q << 16 }])
    when "vmac.f", "vmsc.f"
      p, q = halves(get(o[2])), halves(get(o[3]))
      sg = mn == "vmac.f" ? 1 : -1
      set(o[0], four(lanes(get(o[1])).each_with_index.map { |u, i| bits(num(u) + sg * num(p[i] << 16) * num(q[i] << 16)) }))
    when "vadd.f", "vsub.f"
      sg = mn == "vadd.f" ? 1 : -1
      set(o[0], four(lanes(get(o[1])).zip(lanes(get(o[2]))).map { |x, y| bits(near(num(x) + sg * num(y))) }))
    when "vclr" then set(o[0], [[0] * 16] * 4)
    when "vbcst.32" then set(o[0], [[get(o[1])[0]] * 16])
    when "vbcst.16" then set(o[0], [[(get(o[1])[0] & 0xFFFF) * 0x10001] * 16])
    when "vmov" then set(o[0], get(o[1]))
    when "vband" then set(o[0], [get(o[1])[0].zip(get(o[2])[0]).map { |x, y| x & y }])
    when "vadd.32" then set(o[0], [get(o[1])[0].zip(get(o[2])[0]).map { |x, y| (x + y) & 0xFFFFFFFF }])
    when "vups.2x" then set(o[0], get(o[1])[0].map { |u| int(u) << get(o[2])[0] }.each_slice(8).to_a)
    when "vsrs.2x" then set(o[0], [get(o[1]).flatten.map { |v| (v >> get(o[2])[0]) & 0xFFFFFFFF }])
    when "vlt.bf16", "vge.bf16" # -0 is below 0 for it
      zero = halves(get(o[2]))
      raise "against 0 only" unless zero.all?(&:zero?)
      neg = halves(get(o[1])).each_with_index.sum { |h, i| h[15] << i }
      set(o[0], [mn == "vlt.bf16" ? neg : neg ^ 0xFFFFFFFF])
    when "lshl" then set(o[0], [get(o[2])[0] == 0xFFFFFFF0 ? get(o[1])[0] >> 16 : raise])
    when "vsel.32" then set(o[0], [16.times.map { |i| get(o[get(o[3])[0][i] == 1 ? 2 : 1])[0][i] }])
    when "vextract.64" then o[2][/\d+/].to_i.then { |i| set("#{o[0]}.lo", [get(o[1])[0][2 * i]]); set("#{o[0]}.hi", [get(o[1])[0][2 * i + 1]]) }
    when "inv" then set(o[0], [half(bits(1 / num(get(o[1])[0]))) << 16])
    when "mova", "movx", "mov", "movxm" then set(o[0], [o[1][1..].to_i & 0xFFFFFFFF])
    when "padda" then nil
    else raise "no #{mn}"
    end
  end

  def near(x) = x.zero? ? 0.0 : x # the core's sums have no -0
end

EXPRS = { "swiglu" => ["*", ["silu", "a"], "b"], "gelu" => ["gelu", "a"], "geglu" => ["*", ["gelu_tanh", "a"], "b"], "relu" => ["relu", "a"],
          "tanh" => ["tanh", "a"], "div" => ["/", "a", "b"], "mix" => ["-", ["min", ["neg", "a"], 2.0], ["abs", ["+", "a", 1.5]]] }.freeze
va = [0.0, -0.0, 1e-3, -1e-3, 0.5, -0.5, 1, -1, 2.5, -2.5, 87, -87, 130, -130, 3e3, -3e3] + 48.times.map { |i| (i - 23.7) * 0.37 }
vb = 64.times.map { |i| (i.odd? ? -1 : 1) * (0.3 + i * 0.11) }
va, vb = [va, vb].map { |v| v.map { |x| M.f32(x) } }

kernels = EXPRS.to_h { |n, e| [n, A.kernel(e, "k_#{n}", tries: 6)] }
kernels.each do |n, k|
  m = Machine.new(va, vb)
  k.body.region.nodes.each { |nd| m.run(nd) }
  prog = M.compile(EXPRS[n])
  64.times do |i|
    want = M.run(prog, va[i], vb[i])
    got = [m.out.fetch(i) << 16].pack("V").unpack1("e")
    check(got == want || (got.nan? && want.nan?), "#{n}(#{va[i]}, #{vb[i]}) = #{got}, not #{want}")
  end
  check(k.body.check(copies: 3, pad: k.pad, still: [:stack]).empty?, "#{n}: the replay of three rounds")
  check(k.words.none? { |sz, ops| A.word(ops.reject { |o| o.start_with?("nop") }, sz).nil? }, "#{n}: every word has a format")
end
check(kernels["swiglu"].body.length < 420, "SwiGLU's length #{kernels["swiglu"].body.length}")

# 3. An operation a cycle early: the replay must notice where the schedule leaves no room, and most of it leaves none
body = kernels["swiglu"].body
at = body.instance_variable_get(:@at)
moved = at.keys.each_slice(8).map(&:first)
caught = moved.count do |id|
  t = body.dup
  t.instance_variable_set(:@at, at.merge(id => at[id] - 1))
  !t.check.empty?
end
check(moved.size > 50 && caught * 2 > moved.size, "an operation a cycle early is noticed (#{caught} of #{moved.size})")

# 4. The words of a kernel at their addresses, against the timing model's own checker
kernels.each do |n, k|
  addr = 0
  marks = {}
  names = k.text.lines.map(&:strip)
  rows = []
  names.each do |l|
    if l =~ /\A(\.L\w+):/ then marks[$1] = rows.size
    elsif !l.start_with?(".") && !l.end_with?(":") then rows << l
    end
  end
  check(rows.size == k.words.size, "#{n}: a line a word")
  at = k.words.map { |sz, _| addr.tap { addr += sz } }
  ws = rows.each_with_index.map do |l, i|
    ops = l.split(" ; ").map { |o| XdnaIsa.op(o.sub(/#(\.L\w+)/) { "##{at[marks.fetch($1)]}" }) }
    XdnaIsa::Word.new(at[i], k.words[i][0], ops, nil, i)
  end
  p2 = XdnaIsa::Program.new(ws).check
  check(p2.issues.empty? && p2.stats[:loops] == 1, "#{n}: #{p2.issues.first(2)}")
  check((addr % 16).zero?, "#{n}: whole 16 bytes")
end

# constants of constants, which the op list does not fold
k = A.kernel(["+", ["min", "a", ["relu", -0.013]], ["tanh", ["+", ["abs", 0.833], "b"]]], "consts", tries: 6)
check(k.body.check(copies: 3, pad: k.pad, still: [:stack]).empty?, "constants of constants")
# a value's number must not make a type's name of it (v16)
check(M.source([["+", ["min", "a", ["relu", -0.013]], ["*", ["+", "a", "a"], ["tanh", "b"]]]]).scan(/ (\w+) = /).flatten.none?("v16"), "no variable called v16")

# 5. The header
h = A.source([EXPRS["relu"], EXPRS["div"]], tries: 2)
check(h.include?("smap1(s, s + GSZ, d, NT / 4)") && h.include?("#define MAP_CALL(fn, s, d) if (fn == 0) map0(s, d); else map1(s, d);"), "the header")

# IRON cannot see the stack of assembler, so a kernel stays in what the planner adds up for the C++ one, or stays C++
kernels.each { |n, k| check(k.frame <= 256 * M::FREE_BUFFERS + M.stack([EXPRS[n]]), "#{n}: a frame of #{k.frame}") }
raises(S::Error, "a frame too large") { A::Body.new(M::Builder.new.build(EXPRS["geglu"]), kernels["geglu"].then { M::Builder.new.build(EXPRS["geglu"])[1].args.map(&:id) + (0..99).to_a }, 1) }
A.singleton_class.class_eval do
  alias_method :kernel_, :kernel
  define_method(:kernel) { |*| raise S::Error, "on purpose" }
end
h = A.source([EXPRS["relu"]])
check(h.include?("not scheduled: on purpose") && !h.include?("smap0") && h.include?("map0(") && h.include?(M.calls(1)), "C++ for what has no schedule")

puts "moved a cycle early: noticed in #{caught} of #{moved.size}; cycles for 64 values: #{kernels.map { |n, k| "#{n} #{k.body.length + k.pad}" }.join(", ")}"
puts "#{$PROGRAM_NAME}: #{$passed} checks passed"
