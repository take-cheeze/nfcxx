# frozen_string_literal: false

# blocks with |name, | take the first element of an Array; $' and $& through an alias (rss)
D = { "date" => "w3c", "at_x" => "z" }
D.each { |name, | p name }
D.map { |name, | p name.split(/_/) }
[[1, 2], [3, 4]].each { |a, | p a }
def yy; yield 1, 2; yield [5, 6]; end
yy { |a, | p a }
D.each_with_index { |(k, _), i| p k, i }
D.select { |k, | p k; true }
pr = proc { |a, | a }
p pr.arity, pr.call([7, 8]), pr.call(9), pr.parameters
alias $POSTMATCHX $'
alias $MATCHX $&
def pm(n); return "#{$POSTMATCHX}?" if /\Ais/ =~ n; nil; end
p pm("isPermaLink"), pm("zz")
V = ((0.0r..1.0r) % 0.1r).to_a
p V.size, V[1], V.last
p V.select { _1 <= 0.6r }.size
p (0.0r..1.0r).step(0.25r).to_a, 1.step(2, 0.5).to_a, ((1..10) % 3).to_a
VD = Hash.new { |h, k| (h.fetch(k.to_r, nil) || h.fetch(k.to_f, nil) if k.is_a?(Numeric)) || (h.fetch(k.to_sym, nil) if k.respond_to?(:to_sym)) || (h.fetch(k.to_r, nil) if k.respond_to?(:to_r) && k.to_r != 0r) }
VD[0.0r] ||= {}; VD[0.0r][:a] = 1; VD[0.5r] = { a: 2 }
p VD, VD["0.5"], VD[0.5], VD[:zork]
VD.to_a.each { |k, v| next unless k in Rational; VD[k.to_f] = v }
p VD.keys
Cv = "0.6.7".split(".").first(2).join(".").to_r
p Cv, Rational("0.6"), Rational("0.6.7"[/\A\d+\.\d+/])
def dd(**o) = o
p dd(**[{ a: 1 }, { b: 2 }].prepend({ z: 0 }).inject(&:merge))
at = Hash.new do |h, type| type => Proc | nil; type end
p at[nil], (begin; at[3]; rescue NoMatchingPatternError => e; e.class; end)
o = Object.new
begin; o.instance_variable_set('@itunes_["name"]', 1); rescue NameError => e; puts e.message; end
def fl(klass, name, type, *more); p [name, type, more]; end
[["category", :elements, "categories", "text"], ["image", :attribute, "href"], ["owner", :element]].each { |name, type, *more| fl(1, name, type, *more) }
p 0x100.chr("UTF-8").bytes, "a%s" % :b
