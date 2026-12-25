# Struct, MatchData, String#[]= and iteration forms
def t(l); puts "#{l} #{yield.inspect}"; rescue Exception => e; puts "#{l} #{e.class} #{e.message[0,90]}"; end
P = Struct.new(:a, :b)
K = Struct.new(:a, :b, keyword_init: true)
class Q < Struct.new(:x, :y); def z = x + y; def [](i) = super; end
s = P.new(1, 2)
t(1) { s[:a] }
t(2) { s["b"] }
t(3) { s[1] }
t(4) { s[-1] }
t(5) { s[5] }
t(6) { s[:zz] }
t(7) { s[:a] = 9; s.a }
t(8) { s[1] = 8; s }
t(9) { s == P.new(9, 8) }
t(10) { {s => 1}[P.new(9, 8)] }
t(11) { K.new(a: 1, b: 2).a }
t(12) { K.new(a: 1).b }
t(13) { Q.new(1, 2).z }
t(14) { Q.new(1, 2)[:x] }
t(15) { a, b = *s; [a, b] }
t(16) { case s; in [a, b] then [a, b]; end }
t(17) { case s; in {a:} then a; end }
t(18) { s.to_h }
t(19) { P.new(1,2,3) }
t(20) { P.new(1).to_a }
t(21) { s.dup.tap { |x| x.a = 5 }.a + s.a }
def f(&block) = block.call(1)
def g(&block) = [2].map(&block)
def h(&block) = f(&block)
t(22) { f(&:to_s) }
t(23) { h(&:to_s) }
t(24) { g(&:to_s) }
def k(&block) = [block.class, block.arity]
t(26) { [1,2].sum(0.5) }
t(27) { [[1],[2]].sum([]) }
t(28) { %w[a b].sum("") }
t(29) { [1,2].sum(3) { |x| x * 2 } }
t(30) { begin; raise StopIteration, "x"; rescue => e; e.class.superclass; end }
t(31) { loop { raise StopIteration }; 3 }
t(32) { [StopIteration.ancestors.include?(IndexError)] }
t(33) { P.new(3, 4).each { |x| x } }
t(34) { P.members }
t(35) { P.new([1], 2).dig(:a, 0) }
t(36) { :to_s.to_proc.call(3) }
t(37) { [1].each(&:to_s.to_proc) }
t(38) { %w[a b].map(&:upcase.to_proc) }
NAMES = %i[r1 r2]
D = Struct.new(*NAMES) { def both = [r1, r2] }
DK = Struct.new(*NAMES, keyword_init: true) { def both = [r1, r2] }
KB = Struct.new(:m, :n, keyword_init: true) { def both = [m, n] }
t(39) { D.new(1, 2).both }
t(40) { d = D.new(1); d.r2 = 5; [d.r2, d, D.members] }
t(41) { DK.new(r2: 4).both }
t(42) { KB.new(n: 4) }
t(43) { KB.new(1) }
t(44) { KB.new(zz: 1) }
t(45) { P.new(a: 1, b: 2) }
t(46) { P.new(1, x: 2) }
t(47) { "héllo".dup.tap { |x| x[1] = "e" } }
t(48) { "héllo".dup.tap { |x| x[1, 2] = "" } }
t(49) { "héllo".dup.tap { |x| x[1..] = "" } }
t(52) { "abc".dup.tap { |x| x[9] = "y" } }
t(53) { [1,2,3,4].tap { |x| x[1..2] = [9] } }
t(54) { [1,2,3,4].tap { |x| x[-2..] = 9 } }
t(55) { [1,2,3,4].tap { |x| x[1...1] = [7, 7] } }
t(56) { "ab12"[/(?<w>[a-z]+)(?<n>\d+)/, :n] }
t(57) { m = "ab12".match(/(?<w>[a-z]+)(?<n>\d+)/); [m[:w], m["n"], m.names, m.named_captures, m.regexp] }
t(58) { "ab" =~ /(?<w>b)/; [$~[:w], $~[:zz]] }
t(59) { DK.new(1) }
