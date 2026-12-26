# Core methods that only the prelude has (bsearch, Set's bang methods, MatchData's byte offsets, Enumerator::Chain and others),
# Math's rarer functions and the Enumerators of the blockless bang iterators, compared with CRuby
require 'set'

def show(label)
  puts "#{label}: #{yield.inspect}"
rescue Exception => e
  puts "#{label}: #{e.class} #{e.message}"
end

m = /(?<a>l+)(o)?/.match("héllo x")
show(1) { [m.string, m.to_s, m.byteoffset(0), m.byteoffset(:a) , m.bytebegin(0), m.byteend(0)] }
m2 = /(?<a>l+)(?<b>z)?/.match("héllo x")
show(2) { m2.deconstruct_keys([:zz]) }
show(3) { m2.match(9) }
show(4) { m2.byteoffset(9) }
show(5) { [7.ceildiv(2), -7.ceildiv(2), 7.ceildiv(-2), 5.allbits?(5), 5.anybits?(2), 5.nobits?(2)] }
show(6) { [(2**70).even?, (2**70).odd?] }
show(7) { [Integer.try_convert(1.5), Integer.try_convert(3)] }
show(8) { [[1,3,5,7].bsearch{|x| x>=4}, [1,3,5].bsearch{|x| 3<=>x}, [1,3].bsearch{|x| false}, [1,3,5].bsearch_index{|x| x>=3}, (0..100).bsearch{|x| x>=33}, (0.0..10.0).bsearch{|x| x>=2.5}, (0..).bsearch{|x| x>=1000}, (0...3).bsearch{|x| false}] }
show(9) { [1].bsearch{|x| "a"} }
show(10) { [[1,2,3].fetch_values(0,-1), ([1].fetch_values(5) rescue $!), [1].fetch_values(5){|i| i*2}, [1,2].intersect?([2]), [1,2,2].intersection([2,1],[2]), [1,2,3,2].rfind{|x| x==2}, [1,2,3,2].rindex{|x| x==2}] }
show(11) { [Math.asinh(1), Math.acosh(2), Math.atanh(0.5), Math.erf(1), Math.erfc(1), Math.gamma(5), Math.gamma(0.5), Math.lgamma(0.5), Math.lgamma(-0.5), Math.frexp(1234.0), Math.ldexp(0.5, 3), Math.log1p(1e-5), Math.expm1(1e-5), Math.gamma(171), Math.gamma(172), Math.gamma(23),Math.gamma(24)] }
show(12) { Math.acosh(0) }
show(13) { Math.gamma(-1) }
show(14) { [Math.atanh(1), Math.gamma(0.0), Math.gamma(-0.0), Math.lgamma(-1), Math.lgamma(0)] }
a=Set[1,2,3,4]
show(15) { [a.find_all(&:even?), a.classify(&:odd?), a.divide(&:odd?), a.dup.select!(&:even?), a.dup.select!{true}, a.dup.reject!(&:even?), a.dup.delete_if(&:even?), a.dup.keep_if(&:odd?), a.dup.map!{|x|x*2}, a.dup.replace([9]), a.dup.reset, Set[Set[1],Set[2,Set[3]]].flatten, Set[1].flatten!, Set[Set[1]].flatten!, a.tally, a.take_while{|x| x<3}, a.drop_while{|x| x<3}, a.find_index(3), a.find_index{|x| x==2}, a.min_by{|x| -x}, a.max_by{|x| -x}, a.each_with_index.to_a, a.reverse_each.to_a, a.detect{|x| x>2}, a.reject(&:even?), a.filter!{true}, a.collect!{|x| x}] }
show(16) { [Time.utc(2020,1,2,3,4,5).deconstruct_keys([:year,:month]), Time.utc(2020,1,2,3,4,5).deconstruct_keys(nil)] }
P=Struct.new(:x,:y); D=Data.define(:a,:b)
show(17) { [P.new(1,2).deconstruct_keys([:x]), P.new(1,2).deconstruct_keys(nil), P.new(1,2).deconstruct_keys([:x,:z]), P.new(1,2).deconstruct_keys([:x,:y,:z]), D.new(1,2).deconstruct_keys([:a]), D.new(1,2).deconstruct_keys(nil)] }
show(18) { P.new(1,2).deconstruct_keys(1) }
show(19) { Encoding.compatible?("a","b") }
show(20) { Encoding.compatible?("é","b".b)}
show(21) { Encoding.compatible?("é","\xff".b)}
show(22) { [Encoding.compatible?("é", Encoding::US_ASCII), Encoding::UTF_8.names, Encoding::BINARY.names, Encoding::US_ASCII.names] }
show(23) { [1,2].chain([3]).to_a}
show(24) { [1,2].chain([3]).inspect}
show(25) { ([1].each + [2]).to_a}
show(26) { (1..2).chain([3],4..5).size}
show(27) { Enumerator.product([1,2],[3]).to_a}
show(28) { Enumerator::Chain.new([1],[2]).to_a }
show(29) { ["abc".sum, "é".sum]}
show(30) { "abc".sum(8)}
show(31) { "abc".dedup.frozen?}
show(32) { (+"a").append_as_bytes("é", 255, 300)}
show(33) { "aé".each_codepoint.to_a}
show(34) { "a\nb\n".lines(chomp: true)}
show(35) { "axbxc".lines("x")}
show(36) { "a\n\n\nb".lines("")}
show(37) { "abc".each_grapheme_cluster.to_a }
show(38) { "aé\u{1F600}\n\e\x01\x7f#{'#'}{x}".dump }
show(39) { [nil.rationalize, nil.to_c] }
show(40) { "1+2i".to_c}
show(41) { [ "3.5".to_c, "x".to_c, "i".to_c, "-2i".to_c, "1@2".to_c, "2e2-1.5i".to_c] }
show(42) { [Complex(1,2).fdiv(2), Complex(3,4).magnitude, Complex(1,2).coerce(3), Complex(1,2).finite?, Complex(1,2).infinite?] }
show(43) { [Complex(1,2).numerator, Complex(1,2).denominator, Complex(1,2).to_c] }
show(44) { [[3,1].filter!, [3,1].index, [3,1].sort_by!, [1].find_index, [1].keep_if, [1].delete_if, [1].reject!, [1].select!] }
show(45) { [{a: 1}.transform_values, {a: 1}.keep_if, {a: 1}.delete_if, {a: 1}.reject!] }
show(46) { a=[3,1,2]; [a.select!.with_index{|x,i| i>0}, a, a.sort_by!.with_index{|x,i| x}, a, a.index.with_index{|x,i| i==1}, a.reject!.each{|x| x>5}, a.delete_if.each{|x| x==1}, a.keep_if.with_index{|x,i| i==0}, a.find_index.each{|x| x==2}] }
show(47) { h={a: 1, b: 2, c: 3}; [h.keep_if.with_index{|(k,v),i| i>0}, h, h.delete_if.each{|k,v| v==3}, h, h.reject!.each{|k,v| false}, h.transform_values.with_index{|v,i| [v,i]}] }
show(48) { [3,1].freeze.select!.each{|x| x>1} }
show(49) { h = Hash.new(7); h[1]=2; h[2]=3; h.keep_if.each{|k,v| k==2}; [h, h[9]] }
show(50) { [(1..0).bsearch{true}, (1...1).bsearch{true}, (-5..5).bsearch{|x| x>=-2}, (..10).bsearch{|x| x>=3}, (0.0..1.0).bsearch{|x| x>=0.1}, (-1.0..1.0).bsearch{|x| x>=0}, (1.0..).bsearch{|x| x>=1e10}] }
show(51) { ("a".."c").bsearch{true} }
show(52) { [[1,2].bsearch, [1,2].bsearch_index, (1..2).bsearch, [1].rfind].map(&:inspect) }
show(53) { [Regexp.linear_time?(/a+/), Regexp.linear_time?(/(a)\1/)] }
