# Symbol's String-like methods, as CRuby gives them: name and id2name, the case mappings (a Symbol in the name's encoding),
# [] and slice (a String), <=> and the Comparable operators, succ and next, casecmp and casecmp?, encoding. Then
# String#<=> and String#succ, which Symbol's are made of, and Integer#succ. Only ASCII names here: strings are bytes in
# mrbbc (length, [] and the case mappings of a non-ASCII character differ from CRuby's).
u = "caf\xC3\xA9".to_sym
b = "caf\xC3\xA9".b.to_sym
out = []
out << [:abc.name, :abc.name.frozen?, :abc.id2name, :abc.id2name.frozen?, u.name.encoding.name, b.id2name.encoding.name].inspect
out << [:Abc.upcase, :Abc.downcase, :abc.capitalize, :aBc.swapcase, :"a b".upcase, b.upcase.to_s.encoding.name,
        :abc.upcase.to_s.encoding.name].inspect
out << [:abc[1], :abc[0, 2], :abc[1..], :abc[-1], :abc[5], :abc.slice(1), :abc.slice(0, 2), :abc[/b./]].inspect
out << [:a <=> :b, :b <=> :a, :a <=> :a, :a <=> :ab, :a <=> "a", :a <=> 1, u <=> b, b <=> u].inspect
out << [:a < :b, :b >= :a, :b.between?(:a, :c), :b.clamp(:c, :d), [:c, :a, :b].sort, [:c, :a].max, [:b, :a].min].inspect
out << [:az.succ, :az.next, :zz.succ, :a9.succ, :Zz.succ, :"a.9".succ].inspect
out << [:aBc.casecmp(:AbC), :aBc.casecmp?(:ABC), :a.casecmp(:b), :b.casecmp(:a), :a.casecmp("a"), :a.casecmp?(1)].inspect
out << [:abc.encoding.name, u.encoding.name, b.encoding.name, :abc.encoding == Encoding::US_ASCII].inspect
out << %w[az zz a9 Zz 1.9 a.9 Az-9 -9 *** a-z 9-a ab12 0 zz99 a9z].map(&:succ).inspect
out << ["".succ, "\xFF".b.succ.bytes, "a\xFF".b.succ.bytes, 1.succ, 9223372036854775807.succ, 3.next, -1.succ].inspect
out << ["a" <=> "b", "b" <=> "a", "a" <=> "a", "a" <=> "ab", "ab" <=> "a", "a" <=> 1, "caf\xC3\xA9" <=> "caf\xC3\xA9".b,
        "caf\xC3\xA9".b <=> "caf\xC3\xA9", "abc" <=> "abc".b, ["b", "a", "c"].sort, ["b", "a"].max].inspect
puts out
:abc.upcase!
