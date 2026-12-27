# Forms of core methods that no builtin takes: a String's sets and blocks, a Bignum's bits, Rational and Complex powers, File and GC questions
require "stringio"
def show(n); print n, ": "; begin; r = yield; p r; rescue NoMethodError, NotImplementedError, ArgumentError, TypeError, RangeError, ZeroDivisionError, FloatDomainError => e; puts "#{e.class}: #{e.message}"; end; end
show(1) { r = []; x = "héllo".chars { |c| r << c }; [x, r] }
show(2) { r = []; "ab".bytes { |c| r << c }; "ab".codepoints { |c| r << c }; "ab".grapheme_clusters { |c| r << c }; r }
show(3) { r = []; x = "a b c".split { |c| r << c }; [x, r] }
show(4) { r = []; "a,b,c".split(",", 2) { |c| r << c }; r }
show(5) { ["xxhixx".strip("x"), "xxhixx".lstrip("x"), "xxhixx".rstrip("x"), "0-9a".strip("0-9"), " a ".strip, " a ".lstrip, " a ".rstrip] }
show(6) { s = +"xxhixx"; [s.strip!("x"), s, s.strip!("x"), s.lstrip!("h"), s.rstrip!("i"), s] }
show(7) { [" a ".strip!, "a".strip!, " a".lstrip!, "a ".rstrip!] }
show(8) { ["hello"[/l+/], "hello".match("l+"), "hello".match("z"), "hello".match?("l"), "hello".match?("z"), "hello".match("l", 3).begin(0)] }
show(9) { ["hello".gsub("l"), "hello".gsub(/l/).with_index.map { |x, i| [x, i] }, "hello".gsub(/l/).with_index { |x, i| i.to_s }, "hello".gsub("l", "L"), "hello".gsub(/l/) { |x| x.upcase }] }
show(10) { ["a".upto("c"), "a".upto("c", true), "a".upto("c").to_a, "a".upto("c", true).to_a, "9".upto("11").to_a] }
show(11) { ["héy".each_grapheme_cluster, "héy".each_grapheme_cluster.size, "héy".each_grapheme_cluster.to_a] }
show(12) { x = 2**70; [x[70], x[1], (-x)[71], x.bit_length, (-x).bit_length, (x - 1).bit_length, x.size, 5.size, 5[0], 5[0, 2], 5[1..], 5.bit_length] }
show(13) { x = 2**70; [x.upto(x + 2).to_a.size, x.downto(x - 2).to_a, x.div(1.5), x.ceildiv(1.5), 7.div(2), 7.div(2.0)] }
show(14) { [10.inspect(2), 10.inspect, -7.inspect(2)] }
r = Rational(7, 2)
show(15) { [r**2, r**-2, r**0.5, r**0, r.ceil, r.floor, r.round, r.truncate, (-r).ceil, (-r).floor, (-r).round, (-r).truncate] }
show(16) { x = Rational(12345, 1000); [x.ceil(1), x.floor(1), x.round(1), x.truncate(1), x.round(-1), x.ceil(-1), x.round(2)] }
show(17) { [r.round(half: :even), r.round(half: :down), Rational(5, 2).round(half: :even), Rational(5, 2).round(half: :up)] }
show(18) { [r.rationalize, r.rationalize(1), r.rationalize(Rational(1, 100)), Rational(311, 100).rationalize(Rational(1, 100)), 3.14.rationalize(Rational(1, 100)), 3.14.rationalize, 0.333.rationalize, 1.5.rationalize, 2.0.rationalize, -0.1.rationalize, 1e-20.rationalize, 1e20.rationalize] }
show(19) { [Complex(1, 2)**2, Complex(1, 2)**0, Complex(1, 2)**3, Complex(1, 2)**1] }
show(20) { m = /(b)(x)?(c)/.match("abc"); [m[1, 2], m[0..1], m[-1], m[1], m[0, 9]] }
show(21) { Set[1, 2, 4, 5, 7].divide { |a, b| (a - b).abs == 1 } }
show(22) { [Set[1, 2, 3].divide { |a| a.odd? }] }
show(23) { [(1..5).all?, (1..5).all? { |x| x < 4 }, (1..5).all?(Integer), ("a".."e").all?(String), (1..5).minmax, (1..5).minmax { |a, b| b <=> a }] }
show(24) { e = RuntimeError.new("boom"); [e.detailed_message, e.detailed_message(highlight: true), RuntimeError.new("").detailed_message, RuntimeError.new("a\nb").detailed_message, RuntimeError.new("a\nb").detailed_message(highlight: true)] }
show(25) { ["foo.rb", ".foo", "a/b.rb", "a/b/c.rb", "ab"].map { |f| [File.fnmatch("*.rb", f), File.fnmatch?("*", f), File.fnmatch("**/*.rb", f, File::FNM_PATHNAME), File.fnmatch("a?", f), File.fnmatch("{foo,ab}*", f, File::FNM_EXTGLOB), File.fnmatch("[a-c]*", f), File.fnmatch("*", f, File::FNM_DOTMATCH), File.fnmatch("[!a]*", f)] } }
show(26) { [File.fnmatch("\\*", "*"), File.fnmatch("CAT", "cat"), File.fnmatch("CAT", "cat", File::FNM_CASEFOLD), File.fnmatch("c{at,ub}s", "cats"), File.fnmatch("a/*", "a/.b", File::FNM_PATHNAME), File.fnmatch("**.rb", "lib/x.rb"), File.fnmatch("*/b", "a/b"), File.fnmatch("**/foo", "/a/b/c/foo", File::FNM_PATHNAME), File.fnmatch("**/foo", "a/.b/c/foo", File::FNM_PATHNAME)] }
show(27) { [File.pipe?("/dev/null"), File.chardev?("/dev/null"), File.blockdev?("/x"), File.world_readable?("/dev/null"), File.sticky?("/tmp")] }
show(28) { [Comparable.included_modules, Class.included_modules.include?(Kernel), Module.new.refinements, Dir.home == ENV["HOME"], GC.stress, GC.count.class, GC.enable, GC.disable, GC.enable, GC.measure_total_time] }
show(29) { [Fiber.current_scheduler, Fiber.scheduler, Fiber.blocking?, Thread.ignore_deadlock, IO.try_convert(1), IO.try_convert($stdout) == $stdout, Encoding.locale_charmap, Encoding::UTF_8.ascii_compatible?] }
show(30) { e = Enumerator.product([1, 2], [3, 4]); [e, e.to_a, e.size, e.rewind.class] }
show(31) { e = [1, 2].each + [3]; [e, e.size, e.to_a, (e + [4]).to_a] }
show(32) { s = StringIO.new(+"\uFEFFabc"); [s.set_encoding_by_bom, s.read, StringIO.new("abc").set_encoding_by_bom] }
show(34) { m = /(?<y>\d+)-(?<z>\d+)/.match("12-34"); [m[:y], m["z"], m[1, 2], m.deconstruct_keys([:y]), m.deconstruct_keys([:y, :z, :q])] }
