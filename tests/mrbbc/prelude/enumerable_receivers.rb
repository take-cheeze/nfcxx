# Enumerable of each core collection and of a program's class, with a block and without
class L; include Enumerable; def initialize(*a) = @a = a; def each(&b) = (@a.each(&b); self); end
class Sub < Array; end
def t(n) = puts("#{n}#{$i}: #{(yield.then { |v| v.is_a?(Enumerator) ? v.to_a : v }).inspect}") rescue puts("#{n}#{$i} #{$!.message}")
[[3, 1, 2, 3, nil.to_a.size], L.new(3, 1, 2, 3, 0), Sub.new([3, 1, 2, 3, 0]), (0..4), Set[3, 1, 2, 0]].each_with_index do |o, i|
  $i = i
  t("grep_v#{i}") { o.grep_v(1..2) }; t("grep_vb#{i}") { o.grep_v(1..2) { |x| x * 2 } }
  t("grep#{i}") { o.grep(1..2) }; t("grepb#{i}") { o.grep(1..2) { |x| x * 2 } }
  t(:map) { o.map { _1 + 1 } }; t(:mape) { o.map }
  t(:flat_map) { o.flat_map { [_1, 1] } }; t(:flat_mape) { o.flat_map }; t(:cc) { o.collect_concat { [_1] } }
  t(:sel) { o.select(&:odd?).to_a }; t(:fil) { o.filter }; 
  t(:fm) { o.filter_map { _1 if _1 > 1 } }; t(:fme) { o.filter_map }; t(:rej) { o.reject(&:odd?).to_a }
  t(:part) { o.partition(&:odd?) }; t(:parte) { o.partition }; t(:gb) { o.group_by(&:odd?) }; t(:gbe) { o.group_by }
  t(:sb) { o.sort_by { -_1 } }; t(:sbe) { o.sort_by }; t(:mb) { o.min_by { -_1 } }; t(:mb2) { o.min_by(2) { -_1 } }; t(:mbe) { o.min_by }
  t(:xb) { o.max_by { -_1 } }; t(:xb2) { o.max_by(2) { -_1 } }; t(:mm) { o.minmax_by { -_1 } }; t(:mmx) { o.minmax }
  t(:dw) { o.drop_while { _1 > 1 }.to_a }; t(:tw) { o.take_while { _1 > 1 }.to_a }; t(:ch) { o.chunk(&:odd?) }; t(:cw) { o.chunk_while { _1 < _2 } }
  t(:sw) { o.slice_when { _1 < _2 } }; t(:lz) { o.lazy.map { _1 + 1 }.to_a }; t(:inj) { o.inject(:+) }; t(:inj2) { o.inject(5) { _1 + _2 } }
  t(:red) { o.reduce(1, :+) }; t(:sum) { o.sum { _1 * 2 } }; t(:tally) { o.tally }
  t(:zip) { o.zip([1, 2], [3]) }; t(:es) { o.each_slice(2) }; t(:ec) { o.each_cons(2) }; t(:ewi) { o.each_with_index }; t(:ewo) { o.each_with_object([]) { |x, a| a << x } }
  t(:ee) { o.each_entry.to_a }; t(:re) { o.reverse_each.to_a }; t(:cyc) { o.cycle(2) }; t(:sb4) { o.slice_before(&:odd?) }; t(:sa) { o.slice_after(1) }
  t(:mn) { o.min(2) }; t(:mx) { o.max(2) }; t(:mnb) { o.min { _2 <=> _1 } }; t(:any) { [o.any?(1), o.all?(Integer), o.none?(9), o.one?(1), o.any? { _1 > 2 }] }
  t(:cnt) { [o.count, o.count(3), o.count(&:odd?)] }; t(:fi) { [o.find_index(2), o.find_index { _1 == 2 }, o.find { _1 == 2 }, o.detect { _1 == 9 }] }
  t(:first) { [o.first, o.first(2), o.include?(2), o.member?(9)] }; t(:th) { o.to_h { [_1, 1] } }; t(:ts) { o.to_set.size }
  t(:uniq) { o.uniq.to_a }; t(:uniqb) { o.uniq(&:odd?).to_a }; t(:cmp) { o.compact.to_a }; t(:ztake) { [o.take(2), o.drop(2)].map(&:to_a) }; t(:ib) { o.to_a.each_with_index.map { _1 + _2 } }
end
