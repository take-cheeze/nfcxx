# String#[](regexp) and String#[](regexp, n): the whole match or group n of the first match, nil without one or past the
# groups, and $~ set by it (negative n is CRuby's in the runtime; the pinned mruby's onig gem counts it differently)
def weight_key(name) = name[/category_search_priority_(\w+)_weight/, 1]

s = 'category_search_priority_low_weight'
puts weight_key(s).inspect, weight_key('other').inspect, weight_key(:sym.to_s).inspect
puts s[/priority_(\w+)_(w)eight/, 2], s[/priority_(\w+)_(w)eight/, 0]
puts s[/priority_(\w+)_(w)eight/, 3].inspect, s[/zzz/, 1].inspect, s[/(a)|(z)/, 2].inspect, s[/(a)|(z)/, 1]
puts s[/low/], s[/nope/].inspect, $~.inspect
puts 'abc'[/b/], $~[0], $~.pre_match
puts 'x'[/(y)?x/, 1].inspect
puts '日本語テキスト'[/本(.)/, 1], '日本語テキスト'[/キ.+/]
n = 1
puts s[/_(l)(o)(w)_/, n + 1]
